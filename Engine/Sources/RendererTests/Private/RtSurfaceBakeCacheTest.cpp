#include <ZnRenderer/RtSurfaceBakeCache.h>
#include <ZnRenderer/MaterialShaderCache.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include "TestCVars.h"
#include <gtest/gtest.h>

#include <algorithm>
#include <bit>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// レイトレのヒット面の焼き(Docs/Design/RtSurfaceBake.md §7「焼きの正しさ」)。テスト用マテリアル(Passes/RtSurfaceBakeTest.slang)を
// MaterialShaderCache の SurfaceBake 経路で PSO 化し、RtSurfaceBakeCache で焼いて A / B / C の mip 0 と最上位 mip を読み戻して比べる。
// あわせて、ブロックの書き換え(Dynamic Material Instance)は GPU へ写った後に焼き直すこと・Time の周期・1 フレームの上限を確かめる。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kResolution{ 32 };

		struct TestParams final
		{
			float tint[3];
			float emissiveScale;
		};

		[[nodiscard]] float HalfToFloatLocal(const uint16_t half)
		{
			const uint32_t sign{ (half & 0x8000u) << 16 };
			const uint32_t exponent{ (half >> 10) & 0x1Fu };
			const uint32_t mantissa{ half & 0x3FFu };
			uint32_t bits{ 0 };
			if (exponent == 0)
			{
				return (sign != 0 ? -1.0f : 1.0f) * std::ldexp(static_cast<float>(mantissa), -24);
			}
			if (exponent == 31)
			{
				bits = sign | 0x7F800000u | (mantissa << 13);
			}
			else
			{
				bits = sign | ((exponent + 112u) << 23) | (mantissa << 13);
			}
			return std::bit_cast<float>(bits);
		}

		/** 読み戻した 1 mip(RGBA。8bit は 0..1、16F は float)。 */
		struct Image final
		{
			uint32_t size{ 0 };
			std::vector<float> rgba{};
			[[nodiscard]] const float* At(const uint32_t x, const uint32_t y) const { return &rgba[(static_cast<size_t>(y) * size + x) * 4]; }
		};

		class RtSurfaceBakeCacheTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
					.rootSignature = MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_materials = std::make_unique<MaterialSystem>(*_device);
				_materialShaders = std::make_unique<MaterialShaderCache>(*_device, *_shaders);
				_cache = std::make_unique<RtSurfaceBakeCache>(*_device, *_shaders, *_materials);
				ASSERT_TRUE(_cvars.Set(u8"r.RtSurfaceBake.Resolution", u8"32"));
				ASSERT_TRUE(_cvars.Set(u8"r.RtSurfaceBake.MaxPerFrame", u8"8"));
				ASSERT_TRUE(_cvars.Set(u8"r.RtSurfaceBake.TimeRefreshSeconds", u8"0.5"));
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_cache.reset();
				_materialShaders.reset();
				_materials.reset();
				_pool.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] MeshMaterialBinding MakeBinding(const TestParams& params, const uint8_t contextReads = 0)
			{
				MeshMaterialBinding binding{};
				binding.paramOffset = _materials->RegisterBlock(
					Span<const std::byte>{ reinterpret_cast<const std::byte*>(&params), sizeof(params) });
				binding.rtSurfaceBakePipeline = _materialShaders->GetOrCreate("rt-surface-bake-test",
					_shaders->GetBytecode("Passes.RtSurfaceBakeTest", "CsRtSurfaceBakeTest"), MaterialVertexPath::SurfaceBake);
				binding.rtSurfaceContextReads = contextReads;
				return binding;
			}

			/** 1 フレーム: (flush すれば)マテリアルバッファを写し、要求して焼くパスを積んで実行する。 */
			void RunFrame(const std::vector<MeshMaterialBinding>& bindings, const bool flush = true)
			{
				RenderGraph graph{ *_device, *_pool };
				if (flush)
				{
					_materials->Flush(graph);
				}
				for (const MeshMaterialBinding& binding : bindings)
				{
					(void)_cache->Request(binding);
				}
				_cache->Record(graph);
				graph.Compile();
				_device->WaitCpu(graph.Execute());
			}

			/** 焼いたテクスチャの 1 mip を読み戻す(状態は全シェーダの読みのまま import して CopySrc で読む)。 */
			[[nodiscard]] Image Read(const rhi::TextureHandle texture, const uint32_t mip)
			{
				const rhi::TextureDesc desc{ _device->GetTextureDesc(texture) };
				const bool half{ desc.format == rhi::TextureFormat::R16G16B16A16_Float };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, mip) };
				const rhi::BufferDesc readbackDesc{ .sizeInBytes = layout.totalBytes, .usage = rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::Readback, .debugName = u8"RtSurfaceBakeReadback" };
				const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };
				{
					RenderGraph graph{ *_device, *_pool };
					constexpr rhi::PipelineAccess kRead{
						rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
					const RGTextureHandle source{ graph.ImportTexture(u8"RtSurfaceBakeSource", texture, desc, kRead, kRead) };
					const RGBufferHandle target{ graph.ImportBuffer(u8"RtSurfaceBakeReadback", readback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData final
					{
						RGTextureSRV source{};
					};
					graph.AddComputePass<CopyData>(u8"RtSurfaceBakeReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.source = builder.Read(graph.CreateSRV(source,
								RGTextureSubresourceRange::Mip(static_cast<uint16_t>(mip))), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(target, rhi::PipelineAccess::CopyDst);
						},
						[readback, texture, mip](const RenderGraphRegistry&, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, texture, mip, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				Image image{};
				image.size = (std::max)(desc.width >> mip, 1u);
				image.rgba.resize(static_cast<size_t>(image.size) * image.size * 4);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < image.size; ++y)
				{
					const uint8_t* row{ mapped + static_cast<size_t>(y) * layout.rowPitchInBytes };
					for (uint32_t i{ 0 }; i < image.size * 4; ++i)
					{
						float value{ 0.0f };
						if (half)
						{
							uint16_t bits{ 0 };
							std::memcpy(&bits, row + i * 2, sizeof(bits));
							value = HalfToFloatLocal(bits);
						}
						else
						{
							value = static_cast<float>(row[i]) / 255.0f;
						}
						image.rgba[static_cast<size_t>(y) * image.size * 4 + i] = value;
					}
				}
				_device->DestroyBuffer(readback);
				return image;
			}

			[[nodiscard]] static float TexelUv(const uint32_t index) { return (static_cast<float>(index) + 0.5f) / kResolution; }

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<MaterialSystem> _materials{};
			std::unique_ptr<MaterialShaderCache> _materialShaders{};
			std::unique_ptr<RtSurfaceBakeCache> _cache{};
			ScopedCVars _cvars{};
		};
	}

	// 焼いた値: A = tint × (u, v, 1)・不透明 / B = (emissiveScale, time, 0) / C = (u, 0.25, AO 0.5)。最上位 mip は全体の平均。
	TEST_F(RtSurfaceBakeCacheTest, BakesSurfaceInUvSpaceWithMips)
	{
		const MeshMaterialBinding binding{ MakeBinding(TestParams{ { 1.0f, 0.5f, 0.25f }, 3.0f }) };
		EXPECT_EQ(_cache->Request(binding), nullptr) << "焼く前は null(RT は解析の値)";
		_cache->SetTimeSeconds(2.0f);
		RunFrame({ binding });
		const RtBakedSurface* baked{ _cache->Request(binding) };
		ASSERT_NE(baked, nullptr);
		EXPECT_NE(baked->baseSrv, 0xFFFFFFFFu);
		const RtSurfaceBakeCache::Textures textures{ _cache->TexturesOf(binding.paramOffset) };
		ASSERT_TRUE(textures.base.IsValid());
		ASSERT_EQ(textures.resolution, kResolution);

		const Image base{ Read(textures.base, 0) };
		const Image emissive{ Read(textures.emissive, 0) };
		const Image roughMetal{ Read(textures.roughMetal, 0) };
		constexpr float kUnorm{ 1.0f / 255.0f + 1.0e-4f };
		for (const uint32_t x : { 0u, 7u, 20u, 31u })
		{
			for (const uint32_t y : { 0u, 13u, 31u })
			{
				const float u{ TexelUv(x) };
				const float v{ TexelUv(y) };
				EXPECT_NEAR(base.At(x, y)[0], 1.0f * u, kUnorm) << x << "," << y;
				EXPECT_NEAR(base.At(x, y)[1], 0.5f * v, kUnorm) << x << "," << y;
				EXPECT_NEAR(base.At(x, y)[2], 0.25f, kUnorm);
				EXPECT_NEAR(base.At(x, y)[3], 1.0f, kUnorm);
				EXPECT_NEAR(emissive.At(x, y)[0], 3.0f, 1.0e-3f);
				EXPECT_NEAR(emissive.At(x, y)[1], 2.0f, 1.0e-3f);
				EXPECT_NEAR(roughMetal.At(x, y)[0], u, kUnorm);
				EXPECT_NEAR(roughMetal.At(x, y)[1], 0.25f, kUnorm);
				EXPECT_NEAR(roughMetal.At(x, y)[2], 0.5f, kUnorm);
			}
		}
		// 最上位(1×1)= 全テクセルの平均。u・v の平均は 0.5。8bit の段ごとの丸めが積もるので許容は数段分。
		const uint32_t top{ static_cast<uint32_t>(std::bit_width(kResolution)) - 1u };
		const Image baseTop{ Read(textures.base, top) };
		ASSERT_EQ(baseTop.size, 1u);
		EXPECT_NEAR(baseTop.At(0, 0)[0], 0.5f, 4.0f / 255.0f);
		EXPECT_NEAR(baseTop.At(0, 0)[1], 0.25f, 4.0f / 255.0f);
		EXPECT_NEAR(baseTop.At(0, 0)[2], 0.25f, 4.0f / 255.0f);
		const Image roughTop{ Read(textures.roughMetal, top) };
		EXPECT_NEAR(roughTop.At(0, 0)[0], 0.5f, 4.0f / 255.0f);
	}

	// ブロックの書き換え(Dynamic Material Instance)は、GPU へ写った(Flush した)後のフレームで焼き直す。写る前は焼かない
	// (古い値で焼いて「焼いた版」だけ進むと、二度と焼き直されない)。書き換えが無ければ焼き直さない。
	TEST_F(RtSurfaceBakeCacheTest, RebakesAfterBlockRewriteOnlyOnceUploaded)
	{
		const MeshMaterialBinding binding{ MakeBinding(TestParams{ { 1.0f, 1.0f, 1.0f }, 0.0f }) };
		RunFrame({ binding });
		ASSERT_EQ(_cache->BakeCount(binding.paramOffset), 1u);
		RunFrame({ binding });
		EXPECT_EQ(_cache->BakeCount(binding.paramOffset), 1u) << "書き換えが無ければ焼き直さない";

		const TestParams changed{ { 0.0f, 1.0f, 0.5f }, 7.0f };
		ASSERT_TRUE(_materials->UpdateBlock(binding.paramOffset,
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(&changed), sizeof(changed) }));
		RunFrame({ binding }, /*flush*/ false);
		EXPECT_EQ(_cache->BakeCount(binding.paramOffset), 1u) << "GPU へ写る前に焼いてはいけない";
		RunFrame({ binding });
		ASSERT_EQ(_cache->BakeCount(binding.paramOffset), 2u);

		const RtSurfaceBakeCache::Textures textures{ _cache->TexturesOf(binding.paramOffset) };
		const Image base{ Read(textures.base, 0) };
		EXPECT_NEAR(base.At(31, 31)[0], 0.0f, 1.0f / 255.0f);
		EXPECT_NEAR(base.At(31, 31)[2], 0.5f, 1.0f / 255.0f + 1.0e-4f);
		const Image emissive{ Read(textures.emissive, 0) };
		EXPECT_NEAR(emissive.At(5, 5)[0], 7.0f, 1.0e-2f);
	}

	// Time を読むマテリアルだけ、周期(r.RtSurfaceBake.TimeRefreshSeconds)ごとに焼き直す。
	TEST_F(RtSurfaceBakeCacheTest, RebakesTimeDependentMaterialsOnRefreshPeriod)
	{
		const MeshMaterialBinding timed{ MakeBinding(TestParams{ { 1.0f, 1.0f, 1.0f }, 0.0f }, kRtSurfaceReadTime) };
		const MeshMaterialBinding still{ MakeBinding(TestParams{ { 1.0f, 1.0f, 1.0f }, 0.0f }) };
		_cache->SetTimeSeconds(1.0f);
		RunFrame({ timed, still });
		_cache->SetTimeSeconds(1.25f);
		RunFrame({ timed, still });
		EXPECT_EQ(_cache->BakeCount(timed.paramOffset), 1u) << "周期の前は焼き直さない";
		_cache->SetTimeSeconds(1.6f);
		RunFrame({ timed, still });
		EXPECT_EQ(_cache->BakeCount(timed.paramOffset), 2u);
		EXPECT_EQ(_cache->BakeCount(still.paramOffset), 1u) << "Time を読まないものは焼き直さない";
		const Image emissive{ Read(_cache->TexturesOf(timed.paramOffset).emissive, 0) };
		EXPECT_NEAR(emissive.At(0, 0)[1], 1.6f, 2.0e-3f);
	}

	// 1 フレームの上限を超えた分は次のフレームへ回る(まだ焼いていないものが先)。
	TEST_F(RtSurfaceBakeCacheTest, SpreadsBakesOverFramesByBudget)
	{
		ASSERT_TRUE(_cvars.Set(u8"r.RtSurfaceBake.MaxPerFrame", u8"2"));
		std::vector<MeshMaterialBinding> bindings;
		for (uint32_t index{ 0 }; index < 3; ++index)
		{
			bindings.push_back(MakeBinding(TestParams{ { 1.0f, 1.0f, 1.0f }, static_cast<float>(index) }));
		}
		RunFrame(bindings);
		EXPECT_EQ(_cache->LastStats().bakedLastFrame, 2u);
		EXPECT_EQ(_cache->LastStats().pendingLastFrame, 1u);
		EXPECT_EQ(_cache->Request(bindings[2]), nullptr);
		RunFrame(bindings);
		EXPECT_EQ(_cache->LastStats().bakedLastFrame, 1u);
		for (const MeshMaterialBinding& binding : bindings)
		{
			EXPECT_EQ(_cache->BakeCount(binding.paramOffset), 1u);
		}
	}

	// 焼く CS の無い binding(旧 cooked・既定マテリアル)は要求しても何も起きない。
	TEST_F(RtSurfaceBakeCacheTest, IgnoresBindingsWithoutBakeShader)
	{
		MeshMaterialBinding binding{};
		binding.paramOffset = 0;
		EXPECT_EQ(_cache->Request(binding), nullptr);
		RunFrame({ binding });
		EXPECT_EQ(_cache->LastStats().bakedLastFrame, 0u);
		EXPECT_EQ(_cache->LastStats().entryCount, 0u);
	}
}
