#include "TestCVars.h"
#include "Lighting/CircularOccluderAoPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 円形遮蔽物 AO(r.SSAO.Method 1。ZnShaders/PostProcess/SsaoCircularOccluder.slang)の GPU 検証。
// 解析的に作った深度と法線(床 + 奥の壁 + 空)を入力にして、AO term(R8_Uint・可視率 × 255)が
//  - 空 = 255、開けた床と壁 ≒ 遮蔽なし
//  - 床と壁の入隅の近く = 暗い(直角の入隅のちょうど角は余弦重みで 0.5。そこから少し離れた帯なのでそれより明るい)
// になることを確かめる。射影の定数・深度の線形化・法線の空間・LUT の並びのどれかが違うと、入隅が暗くならないか開けた面が暗くなる。
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 256 }; // R8 の読み戻しの行ピッチ(256 の倍数)とそろえる
		constexpr float kNear{ 0.1f };
		constexpr float kFovY{ 1.0471976f }; // 60°
		constexpr float kFloorY{ -1.0f };    // 床: y = -1(法線 +Y)
		constexpr float kWallZ{ 4.0f };      // 壁: view 空間の深さ 4(法線 = カメラ向き)
		constexpr float kWallTopY{ 0.8f };   // 壁の上端。これより上は空

		enum class Surface : uint8_t { Sky, Floor, Wall };

		struct ScenePixel final
		{
			Surface surface{ Surface::Sky };
			float viewZ{ 0.0f };          // 正の view 空間深度
			float distanceToCorner{ 0.0f }; // 床 = 壁までの距離、壁 = 床からの高さ
		};

		/** カメラは原点・-Z 向き(view = world)。画素の中心を通るレイと床 / 壁の交点。 */
		[[nodiscard]] ScenePixel TraceScene(const uint32_t x, const uint32_t y)
		{
			const float tanHalf{ std::tan(kFovY * 0.5f) };
			const float ndcY{ 1.0f - 2.0f * (static_cast<float>(y) + 0.5f) / static_cast<float>(kSize) };
			const float dirY{ ndcY * tanHalf }; // 深さ 1 あたりの y
			(void)x; // 床も壁も x に依らない
			ScenePixel pixel{};
			if (dirY < 0.0f)
			{
				const float floorZ{ kFloorY / dirY };
				if (floorZ < kWallZ)
				{
					pixel.surface = Surface::Floor;
					pixel.viewZ = floorZ;
					pixel.distanceToCorner = kWallZ - floorZ;
					return pixel;
				}
			}
			const float wallY{ dirY * kWallZ };
			if (wallY <= kWallTopY)
			{
				pixel.surface = Surface::Wall;
				pixel.viewZ = kWallZ;
				pixel.distanceToCorner = wallY - kFloorY;
			}
			return pixel;
		}

		struct BandMeans final
		{
			float floorOpen{ 0.0f };   // 壁から 1.5 以上離れた床
			float floorCorner{ 0.0f }; // 壁から 0.05〜0.25 の床
			float wallOpen{ 0.0f };    // 床から 1.2〜1.6 の壁
			float wallCorner{ 0.0f };  // 床から 0.05〜0.25 の壁
		};

		class CircularOccluderAoPassTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				// Full(+ GPU-based validation): 小さい入力の安いスイートで、既定の手法でないため RenderCheck の gpu-validation が通らない経路。
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full,
					.rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_pass = std::make_unique<CircularOccluderAoPass>(*_device, *_shaders, *_psoCache);

				// 入力: reverse-Z 無限遠の深度(near / viewZ。空は 0)と、oct 符号化したワールド法線(G-Buffer と同じ [0,1] 域)。
				std::vector<float> depth(static_cast<size_t>(kSize) * kSize, 0.0f);
				std::vector<float> normal(static_cast<size_t>(kSize) * kSize * 4, 0.5f);
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const ScenePixel pixel{ TraceScene(x, y) };
						const size_t i{ static_cast<size_t>(y) * kSize + x };
						if (pixel.surface == Surface::Sky)
						{
							continue;
						}
						depth[i] = kNear / pixel.viewZ;
						// OctEncode: 床 (0,1,0) → (0.5, 1.0)、壁 (0,0,1) → (0.5, 0.5)。
						normal[i * 4 + 0] = 0.5f;
						normal[i * 4 + 1] = pixel.surface == Surface::Floor ? 1.0f : 0.5f;
					}
				}
				_depth = CreateTexture(u8"OccluderAoTestDepth", rhi::TextureFormat::R32_Float, depth.data(), 4);
				_normal = CreateTexture(u8"OccluderAoTestNormal", rhi::TextureFormat::R32G32B32A32_Float, normal.data(), 16);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_pass.reset();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::TextureHandle CreateTexture(const char8_t* name, const rhi::TextureFormat format,
				const void* data, const uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				_textures.push_back(texture);

				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"OccluderAoTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(data) + static_cast<size_t>(y) * kSize * bytesPerPixel,
						static_cast<size_t>(kSize) * bytesPerPixel);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			/** パス群を 1 回走らせ、AO term(R8_Uint)を読み戻す。 */
			[[nodiscard]] std::vector<uint8_t> Run(const int32_t qualityLevel, const uint32_t temporalNoiseIndex)
			{
				constexpr uint32_t kRowPitch{ kSize }; // R8 × 256 画素 = 256 B(D3D12 の行ピッチの単位とちょうど同じ)
				const rhi::BufferDesc readbackDesc{ .sizeInBytes = static_cast<uint64_t>(kRowPitch) * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OccluderAoTestReadback" };
				const rhi::BufferHandle readback{ _device->CreateBuffer(readbackDesc) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const auto import = [&](const char8_t* name, const rhi::TextureHandle texture) -> RGTextureHandle
					{
						return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
							rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel);
					};
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					view.SetViewTransforms(Matrix44f::Identity, Matrix44f::PerspectiveInfiniteReverseRh(kFovY, 1.0f, kNear));
					// b1(PerView)。このパスは射影を自前の定数で受けるので中身は使わないが、束縛は要る。
					const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(1024, 256) };
					std::memset(viewConstants.cpuAddress, 0, 1024);
					view.SetViewConstants(viewConstants.gpuAddress);

					CircularOccluderAoSettings settings{};
					settings.qualityLevel = qualityLevel;
					settings.temporalNoiseIndex = temporalNoiseIndex;
					const RGTextureHandle output{ _pass->AddPasses(graph, view, import(u8"OccluderAoTestDepth", _depth),
						import(u8"OccluderAoTestNormal", _normal), settings) };

					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OccluderAoTestReadback", readback, readbackDesc,
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct CopyData
					{
						RGTextureSRV term{};
					};
					graph.AddComputePass<CopyData>(u8"OccluderAoTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.term = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, output](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
						});
					graph.Compile();
					EXPECT_EQ(graph.ValidationErrorCount(), 0u);
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				std::vector<uint8_t> pixels(static_cast<size_t>(kSize) * kSize);
				std::memcpy(pixels.data(), _device->GetMappedAddress(readback), pixels.size());
				_device->DestroyBuffer(readback);
				return pixels;
			}

			/** 帯ごとの可視率の平均(0..1)。左右の端(画面の外の標本が多い列)は外す。 */
			[[nodiscard]] static BandMeans Measure(const std::vector<uint8_t>& pixels)
			{
				double sums[4]{};
				uint32_t counts[4]{};
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					const ScenePixel pixel{ TraceScene(kSize / 2, y) };
					int32_t band{ -1 };
					if (pixel.surface == Surface::Floor)
					{
						band = pixel.distanceToCorner >= 1.5f ? 0 : (pixel.distanceToCorner >= 0.05f && pixel.distanceToCorner <= 0.25f ? 1 : -1);
					}
					else if (pixel.surface == Surface::Wall)
					{
						band = (pixel.distanceToCorner >= 1.2f && pixel.distanceToCorner <= 1.6f) ? 2
							: (pixel.distanceToCorner >= 0.05f && pixel.distanceToCorner <= 0.25f ? 3 : -1);
					}
					if (band < 0)
					{
						continue;
					}
					for (uint32_t x{ kSize / 4 }; x < kSize * 3 / 4; ++x)
					{
						sums[band] += pixels[static_cast<size_t>(y) * kSize + x] / 255.0;
						++counts[band];
					}
				}
				for (const uint32_t count : counts)
				{
					EXPECT_GT(count, 0u) << "帯に画素が無い(場面の作り方を確かめる)";
				}
				return BandMeans{ static_cast<float>(sums[0] / (std::max)(counts[0], 1u)), static_cast<float>(sums[1] / (std::max)(counts[1], 1u)),
					static_cast<float>(sums[2] / (std::max)(counts[2], 1u)), static_cast<float>(sums[3] / (std::max)(counts[3], 1u)) };
			}

			static void ExpectCornerOcclusion(const std::vector<uint8_t>& pixels, const char* label)
			{
				// 空は遮蔽なし(パスが必ず書く)。
				uint32_t skyPixels{ 0 };
				uint32_t skyNot255{ 0 };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					if (TraceScene(0, y).surface != Surface::Sky)
					{
						continue;
					}
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						++skyPixels;
						skyNot255 += pixels[static_cast<size_t>(y) * kSize + x] != 255 ? 1u : 0u;
					}
				}
				EXPECT_GT(skyPixels, 0u) << label;
				EXPECT_EQ(skyNot255, 0u) << label << ": 空の画素は 255";

				const BandMeans means{ Measure(pixels) };
				std::printf("[occluder-ao] %s  floorOpen %.3f  floorCorner %.3f  wallOpen %.3f  wallCorner %.3f\n",
					label, means.floorOpen, means.floorCorner, means.wallOpen, means.wallCorner);
				EXPECT_GT(means.floorOpen, 0.93f) << label << ": 開けた床は遮蔽されない(自己遮蔽が出ていないか)";
				EXPECT_GT(means.wallOpen, 0.93f) << label << ": 開けた壁は遮蔽されない";
				// 直角の入隅のちょうど角は 0.5(余弦重み)。そこから 0.05〜0.25 離れた帯は、それより明るく、開けた面よりはっきり暗い。
				EXPECT_LT(means.floorCorner, 0.85f) << label << ": 入隅の床が暗くならない";
				EXPECT_GT(means.floorCorner, 0.45f) << label << ": 入隅の床が角の理論値より暗い";
				EXPECT_LT(means.wallCorner, 0.85f) << label << ": 入隅の壁が暗くならない";
				EXPECT_GT(means.wallCorner, 0.45f) << label << ": 入隅の壁が角の理論値より暗い";
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<CircularOccluderAoPass> _pass{};
			std::vector<rhi::TextureHandle> _textures{};
			rhi::TextureHandle _depth{};
			rhi::TextureHandle _normal{};
		};
	}

	/** 既定の設定(13 タップのフィルタ)で、全品質段が入隅を暗く・開けた面と空を明るく出す。 */
	TEST_F(CircularOccluderAoPassTest, CornerIsOccludedAndOpenSurfacesAreNot)
	{
		const char* const labels[]{ "low", "medium", "high", "ultra" };
		for (int32_t quality{ 0 }; quality < 4; ++quality)
		{
			ExpectCornerOcclusion(Run(quality, 0), labels[quality]);
		}
	}

	/** フィルタ無し(メインが最終の AO term を直接書く)と 5 タップでも同じ結果の範囲に入る。 */
	TEST_F(CircularOccluderAoPassTest, FilterModesAgreeOnBandMeans)
	{
		ScopedCVars cvars{};
		ASSERT_TRUE(cvars.Set(u8"r.SSAO.Occluder.Filter", u8"2"));
		const BandMeans large{ Measure(Run(2, 0)) };
		ASSERT_TRUE(cvars.Set(u8"r.SSAO.Occluder.Filter", u8"0"));
		const std::vector<uint8_t> unfiltered{ Run(2, 0) };
		ExpectCornerOcclusion(unfiltered, "filter0");
		ASSERT_TRUE(cvars.Set(u8"r.SSAO.Occluder.Filter", u8"1"));
		const std::vector<uint8_t> fiveTap{ Run(2, 0) };
		ExpectCornerOcclusion(fiveTap, "filter1");
		// フィルタは均すだけで平均の明るさを動かさない(帯の平均が 0.03 以内)。
		const BandMeans raw{ Measure(unfiltered) };
		EXPECT_NEAR(raw.floorCorner, large.floorCorner, 0.03f);
		EXPECT_NEAR(raw.wallCorner, large.wallCorner, 0.03f);
		EXPECT_NEAR(raw.floorOpen, large.floorOpen, 0.03f);
	}

	/** 同じ時間位相なら同じ画(決定的)。位相を変えると画素は変わるが、帯の平均はほぼ同じ(テンポラル蓄積で均せる雑音)。 */
	TEST_F(CircularOccluderAoPassTest, SameNoiseIndexIsDeterministicAndOtherIndexKeepsTheMean)
	{
		const std::vector<uint8_t> first{ Run(1, 0) };
		const std::vector<uint8_t> second{ Run(1, 0) };
		EXPECT_EQ(first, second) << "同じ入力・同じ位相で画が変わる";

		const std::vector<uint8_t> other{ Run(1, 17) };
		EXPECT_NE(first, other) << "時間位相を変えても乱数が変わらない";
		const BandMeans a{ Measure(first) };
		const BandMeans b{ Measure(other) };
		EXPECT_NEAR(a.floorCorner, b.floorCorner, 0.03f);
		EXPECT_NEAR(a.wallCorner, b.wallCorner, 0.03f);
	}
}
