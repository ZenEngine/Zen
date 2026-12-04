#include "Post/TemporalAntiAliasingPass.h"
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 既定の TAA(TemporalAntiAliasingPass。Docs/Design/TemporalAntiAliasing.md §8)のパス単体テスト。合成した入力(128²)を
// ジッタ付きで何フレームも流し、出力を読み戻して見る。静止カメラ(透視・無限遠 reverse-Z)。
//  1. 一様な画像は蓄積・シャープンを経ても変わらない(a も保つ)
//  2. 静止した斜めの縁が、面積のカバー率(解析値)へ収束する(AA なしより十分小さい誤差)
//  3. 動く明るい四角が去った画素に残像が残らない(背景は分散の大きい市松 = 分散クリップだけでは消えない入力)
//  4. reactive = 1 の画素は履歴に依存しない(違う履歴から同じ出力)
//  5. 極端な HDR(fp16 の上限近く)でも有限・非負
namespace zen::test
{
	namespace
	{
		constexpr uint32_t kSize{ 128 };
		constexpr float kNear{ 0.1f };
		using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;

		[[nodiscard]] uint16_t FloatToHalf(float value)
		{
			union { float f; uint32_t u; } bits{ value };
			const uint32_t sign{ (bits.u >> 16) & 0x8000 };
			const int32_t exponent{ static_cast<int32_t>((bits.u >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mantissa{ (bits.u >> 13) & 0x3FF };
			if (exponent <= 0) { return static_cast<uint16_t>(sign); }
			if (exponent >= 31) { return static_cast<uint16_t>(sign | 0x7BFF); }
			return static_cast<uint16_t>(sign | (static_cast<uint32_t>(exponent) << 10) | mantissa);
		}

		[[nodiscard]] float HalfToFloat(const uint16_t h)
		{
			const uint32_t sign{ static_cast<uint32_t>(h >> 15) << 31 };
			const uint32_t exponent{ static_cast<uint32_t>((h >> 10) & 0x1F) };
			const uint32_t mantissa{ static_cast<uint32_t>(h & 0x3FF) };
			uint32_t bits{ sign };
			if (exponent == 31)
			{
				bits |= 0x7F800000u | (mantissa << 13); // Inf / NaN を保つ(有限性の検査に使う)
			}
			else if (exponent != 0)
			{
				bits |= ((exponent + 127 - 15) << 23) | (mantissa << 13);
			}
			float f{};
			std::memcpy(&f, &bits, sizeof(f));
			return f;
		}

		/**
		* 1 フレームの入力(CPU で作る)。各関数は標本点(ジッタで動いた画面座標・y 下向き)を受ける:
		* color = 灰色の明るさ(rgb 同じ)、viewZ = カメラからの距離(m)、moving = velocity を書く画素か。
		*/
		template <class ColorFn, class DepthFn, class MovingFn>
		struct FrameScene final
		{
			ColorFn color;
			DepthFn viewZ;
			MovingFn moving;
			float velocityX{ 0.0f };                         // 動く画素の velocity(UV。cur − prev)
			float alpha{ 1.0f };
			const std::vector<uint8_t>* reactive{ nullptr }; // R8(無ければ無し)
		};

		const auto kNotMoving = [](float, float) { return false; };
		const auto kFar = [](float, float) { return 10.0f; };

		template <class ColorFn, class DepthFn, class MovingFn = decltype(kNotMoving)>
		[[nodiscard]] FrameScene<ColorFn, DepthFn, MovingFn> MakeScene(ColorFn color, DepthFn viewZ, MovingFn moving = kNotMoving)
		{
			return FrameScene<ColorFn, DepthFn, MovingFn>{ color, viewZ, moving };
		}

		struct Image final
		{
			std::vector<float> rgba; // kSize² × 4
			[[nodiscard]] float Luma(uint32_t x, uint32_t y) const
			{
				const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
				return (rgba[i] + rgba[i + 1] + rgba[i + 2]) / 3.0f;
			}
		};

		class TemporalAntiAliasingTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
				if (!_device)
				{
					GTEST_SKIP() << "RHI デバイスを生成できません。";
				}
				_device->ClearValidationMessages();
				_pool = std::make_unique<RenderGraphResourcePool>(*_device);
				_shaders = std::make_unique<ShaderLibrary>();
				_psoCache = std::make_unique<PsoCache>(*_device);
				_pass = std::make_unique<TemporalAntiAliasingPass>(*_device, *_shaders, *_psoCache);
				ResetHistory();
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_colorHistory.reset();
				_accumulationHistory.reset();
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_pass.reset();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** 履歴を作り直す(= 初回から)。フレーム番号も 0 から。 */
			void ResetHistory()
			{
				_colorHistory = std::make_unique<HistoryTexture>(*_device, u8"TaaTestColorHistory", rhi::PipelineAccess::SrvCompute);
				_accumulationHistory = std::make_unique<HistoryTexture>(*_device, u8"TaaTestAccumulationHistory", rhi::PipelineAccess::SrvCompute);
				_frame = 0;
			}

			[[nodiscard]] rhi::TextureHandle CreateFilled(rhi::TextureFormat format, const void* texels, uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = u8"TaaTestInput";
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"TaaTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(texels) + static_cast<size_t>(y) * kSize * bytesPerPixel,
						static_cast<size_t>(kSize) * bytesPerPixel);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				_textures.push_back(texture);
				return texture;
			}

			[[nodiscard]] RGTextureHandle Import(RenderGraph& graph, const char8_t* name, rhi::TextureHandle texture) const
			{
				return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
					rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
			}

			/** 1 フレームを流して出力を読む。ジッタは Halton(2,3) 8 位相(既定の TAA と同じ)。 */
			template <class Scene>
			[[nodiscard]] Image RunFrame(const Scene& scene, float sharpness)
			{
				const TemporalJitterPixels jitter{ HaltonJitterPixels(_frame, 8) };
				// NDC で +2·px/W・+2·py/H → 画面(y 下向き)で (+px, −py) ずれる。画素中心が見る位置 = 中心 − ずれ。
				const float shiftX{ jitter.x };
				const float shiftY{ -jitter.y };
				std::vector<uint16_t> color(static_cast<size_t>(kSize) * kSize * 4);
				std::vector<float> depth(static_cast<size_t>(kSize) * kSize);
				std::vector<uint16_t> velocity(static_cast<size_t>(kSize) * kSize * 2, 0);
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const float sx{ static_cast<float>(x) + 0.5f - shiftX };
						const float sy{ static_cast<float>(y) + 0.5f - shiftY };
						const size_t i{ static_cast<size_t>(y) * kSize + x };
						const uint16_t v{ FloatToHalf(scene.color(sx, sy)) };
						color[i * 4 + 0] = v;
						color[i * 4 + 1] = v;
						color[i * 4 + 2] = v;
						color[i * 4 + 3] = FloatToHalf(scene.alpha);
						depth[i] = kNear / scene.viewZ(sx, sy);
						if (scene.moving(sx, sy))
						{
							velocity[i * 2 + 0] = FloatToHalf(scene.velocityX);
						}
					}
				}
				const rhi::TextureHandle colorTexture{ CreateFilled(rhi::TextureFormat::R16G16B16A16_Float, color.data(), 8) };
				const rhi::TextureHandle depthTexture{ CreateFilled(rhi::TextureFormat::R32_Float, depth.data(), 4) };
				const rhi::TextureHandle velocityTexture{ CreateFilled(rhi::TextureFormat::R16G16_Float, velocity.data(), 4) };
				rhi::TextureHandle reactiveTexture{};
				if (scene.reactive != nullptr)
				{
					reactiveTexture = CreateFilled(rhi::TextureFormat::R8_Unorm, scene.reactive->data(), 1);
				}
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"TaaTestReadback" }) };
				_buffers.push_back(readback);

				_device->BeginFrame();
				{
					RenderView view{};
					view.SetDimensions(kSize, kSize);
					const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, kNear) };
					view.SetViewTransforms(Matrix44f::Identity, viewToClip);
					view.SetNearPlane(kNear);
					view.SetPrevViewProj(view.GetViewProj());
					view.SetFrameIndex(_frame);
					PerViewConstants perView{};
					perView.viewProj = view.GetViewProj();
					perView.invViewProj = view.GetViewProj().InverseFast();
					perView.prevViewProj = perView.viewProj;
					perView.prevInvViewProj = perView.invViewProj;
					perView.invViewProjUnjittered = perView.invViewProj;
					perView.frameIndex = static_cast<uint32_t>(_frame);
					perView.jitter = Vector2f{ jitter.x * 2.0f / static_cast<float>(kSize), jitter.y * 2.0f / static_cast<float>(kSize) };
					perView.manualExposure = 1.0f;
					const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
					std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
					view.SetViewConstants(viewConstants.gpuAddress);

					RenderGraph graph{ *_device, *_pool };
					TemporalAntiAliasingInputs inputs{};
					inputs.sceneColor = Import(graph, u8"TaaTestColor", colorTexture);
					inputs.sceneDepth = Import(graph, u8"TaaTestDepth", depthTexture);
					inputs.velocity = Import(graph, u8"TaaTestVelocity", velocityTexture);
					if (reactiveTexture.IsValid())
					{
						inputs.reactiveMask = Import(graph, u8"TaaTestReactive", reactiveTexture);
					}
					TemporalAntiAliasingSettings settings{};
					settings.sharpness = sharpness;
					const RGTextureHandle output{ _pass->AddPasses(graph, inputs, view, *_colorHistory, *_accumulationHistory, settings) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"TaaTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct ReadbackData { RGTextureSRV source{}; };
					graph.AddComputePass<ReadbackData>(u8"TaaTestReadbackCopy",
						[&](ComputePassBuilder& builder, ReadbackData& data)
						{
							data.source = builder.Read(graph.CreateSRV(output), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, output](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(output), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				++_frame;

				Image image{};
				image.rgba.resize(static_cast<size_t>(kSize) * kSize * 4);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					const uint16_t* row{ reinterpret_cast<const uint16_t*>(mapped + static_cast<size_t>(y) * kRowPitch) };
					for (uint32_t i{ 0 }; i < kSize * 4; ++i)
					{
						image.rgba[static_cast<size_t>(y) * kSize * 4 + i] = HalfToFloat(row[i]);
					}
				}
				return image;
			}

			static constexpr uint32_t kRowPitch{ kSize * 8 };
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<TemporalAntiAliasingPass> _pass{};
			std::unique_ptr<HistoryTexture> _colorHistory{};
			std::unique_ptr<HistoryTexture> _accumulationHistory{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
			uint64_t _frame{ 0 };
		};

	}

	TEST_F(TemporalAntiAliasingTest, ConstantImageIsPreservedWithAndWithoutSharpening)
	{
		for (const float sharpness : { 0.0f, 1.0f })
		{
			ResetHistory();
			auto scene{ MakeScene([](float, float) { return 0.37f; }, kFar) };
			scene.alpha = 0.25f;
			Image last{};
			for (uint32_t i{ 0 }; i < 12; ++i)
			{
				last = RunFrame(scene, sharpness);
			}
			float worst{ 0.0f };
			float worstAlpha{ 0.0f };
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
					for (uint32_t c{ 0 }; c < 3; ++c) { worst = (std::max)(worst, std::abs(last.rgba[i + c] - 0.37f)); }
					worstAlpha = (std::max)(worstAlpha, std::abs(last.rgba[i + 3] - 0.25f));
				}
			}
			EXPECT_LT(worst, 2.0e-3f) << "一様な画像が変わった(sharpness = " << sharpness << ")";
			EXPECT_LT(worstAlpha, 1.0e-3f) << "a が保たれていない(sharpness = " << sharpness << ")";
		}
	}

	TEST_F(TemporalAntiAliasingTest, StaticEdgeConvergesToAreaCoverage)
	{
		// 傾いた縁(20°): 片側 0.12、反対側 0.02。点標本(ジッタ付き)を蓄積して、画素の面積のカバー率に近づくこと。
		// 明るさは低く取る: 混合は可逆トーンマップ(c / (1 + max))の空間なので、明るい縁は暗い側へ寄る(設計どおりの性質)。
		// 0.12 以下ならトーンマップはほぼ線形で、縁の明るさの偏りを見分けられる。
		constexpr float kLow{ 0.02f };
		constexpr float kHigh{ 0.12f };
		const float angle{ Math::DegreesToRadians(20.0f) };
		const float nx{ std::cos(angle) };
		const float ny{ std::sin(angle) };
		const auto inside = [nx, ny](float x, float y) { return (x - 64.3f) * nx + (y - 63.7f) * ny > 0.0f; };
		const auto scene{ MakeScene([inside](float x, float y) { return inside(x, y) ? kHigh : kLow; }, kFar) };
		Image last{};
		for (uint32_t i{ 0 }; i < 48; ++i)
		{
			last = RunFrame(scene, 0.0f);
		}
		double errorTaa{ 0.0 };
		double errorPoint{ 0.0 };
		double signedTaa{ 0.0 };
		uint32_t edgePixels{ 0 };
		for (uint32_t y{ 8 }; y < kSize - 8; ++y)
		{
			for (uint32_t x{ 8 }; x < kSize - 8; ++x)
			{
				// 解析値: 画素の 16×16 の副標本の平均。
				uint32_t hits{ 0 };
				for (uint32_t sy{ 0 }; sy < 16; ++sy)
				{
					for (uint32_t sx{ 0 }; sx < 16; ++sx)
					{
						hits += inside(static_cast<float>(x) + (static_cast<float>(sx) + 0.5f) / 16.0f,
							static_cast<float>(y) + (static_cast<float>(sy) + 0.5f) / 16.0f) ? 1u : 0u;
					}
				}
				const float coverage{ static_cast<float>(hits) / 256.0f };
				if (coverage <= 0.0f || coverage >= 1.0f)
				{
					continue; // 縁を含む画素だけを見る
				}
				const float expected{ kLow + (kHigh - kLow) * coverage };
				const float point{ inside(static_cast<float>(x) + 0.5f, static_cast<float>(y) + 0.5f) ? kHigh : kLow };
				errorTaa += std::abs(last.Luma(x, y) - expected);
				signedTaa += last.Luma(x, y) - expected;
				errorPoint += std::abs(point - expected);
				++edgePixels;
			}
		}
		ASSERT_GT(edgePixels, 100u);
		// 誤差は明暗の差(0.1)で割った値で見る。
		const double contrast{ static_cast<double>(kHigh - kLow) };
		const double meanTaa{ errorTaa / edgePixels / contrast };
		const double meanPoint{ errorPoint / edgePixels / contrast };
		const double meanSigned{ signedTaa / edgePixels / contrast };
		std::printf("[taa edge] edge pixels %u / mean |err| / contrast: TAA %.4f / point %.4f / mean signed TAA %+.4f\n",
			edgePixels, meanTaa, meanPoint, meanSigned);
		EXPECT_LT(meanTaa, 0.5 * meanPoint) << "縁が面積のカバー率へ近づいていない";
		EXPECT_LT(std::abs(meanSigned), 0.1) << "縁の明るさが片側へ偏っている";
	}

	TEST_F(TemporalAntiAliasingTest, DisocclusionLeavesNoGhostBehindMovingObject)
	{
		// 背景 = 50 m の市松(2 px・0.05 / 0.30。分散が大きいので分散クリップだけでは残像が消えない)。
		// 手前 = 2 m の明るい四角(4.0)が 1 フレーム 3 px ずつ右へ動く。四角が去った画素(直前のフレームで四角だった帯)を見る。
		constexpr float kStep{ 3.0f };
		const auto checker = [](float x, float y)
		{
			return ((static_cast<int32_t>(std::floor(x / 2.0f)) + static_cast<int32_t>(std::floor(y / 2.0f))) & 1) != 0 ? 0.30f : 0.05f;
		};
		float left{ 20.0f };
		const float top{ 48.0f };
		const float sizePx{ 28.0f };
		double ghost{ 0.0 };
		uint32_t ghostPixels{ 0 };
		for (uint32_t i{ 0 }; i < 16; ++i)
		{
			const float x0{ left };
			const auto inSquare = [x0, top, sizePx](float x, float y) { return x >= x0 && x < x0 + sizePx && y >= top && y < top + sizePx; };
			auto scene{ MakeScene([inSquare, checker](float x, float y) { return inSquare(x, y) ? 4.0f : checker(x, y); },
				[inSquare](float x, float y) { return inSquare(x, y) ? 2.0f : 50.0f; }, inSquare) };
			scene.velocityX = kStep / static_cast<float>(kSize); // cur − prev(UV)
			const Image image{ RunFrame(scene, 0.0f) };
			if (i >= 6)
			{
				// 直前のフレームで四角が覆っていて、今は背景の帯 [x0 − 3, x0)。上下の縁の 2 行は除く。
				for (uint32_t y{ static_cast<uint32_t>(top) + 2 }; y < static_cast<uint32_t>(top + sizePx) - 2; ++y)
				{
					for (uint32_t x{ static_cast<uint32_t>(x0 - kStep) }; x < static_cast<uint32_t>(x0) - 1; ++x)
					{
						ghost += image.Luma(x, y);
						++ghostPixels;
					}
				}
			}
			left += kStep;
		}
		ASSERT_GT(ghostPixels, 0u);
		const double mean{ ghost / ghostPixels };
		std::printf("[taa ghost] revealed pixels %u / mean luma %.4f (background mean 0.175, object 4.0)\n", ghostPixels, mean);
		EXPECT_LT(mean, 0.35) << "四角が去った画素に残像が残っている(ディスオクルージョン)";
	}

	TEST_F(TemporalAntiAliasingTest, ReactivePixelsDoNotDependOnHistory)
	{
		// 違う履歴(0.2 / 0.7 を 8 フレーム)のあとに、同じ画像(市松)を reactive = 1 で 1 フレーム。出力が一致すること。
		const std::vector<uint8_t> reactive(static_cast<size_t>(kSize) * kSize, 255);
		const auto checker = [](float x, float y)
		{
			return ((static_cast<int32_t>(std::floor(x / 3.0f)) + static_cast<int32_t>(std::floor(y / 3.0f))) & 1) != 0 ? 0.9f : 0.1f;
		};
		std::vector<Image> results{};
		for (const float historyValue : { 0.2f, 0.7f })
		{
			ResetHistory();
			const auto warmup{ MakeScene([historyValue](float, float) { return historyValue; }, kFar) };
			for (uint32_t i{ 0 }; i < 8; ++i)
			{
				(void)RunFrame(warmup, 0.0f);
			}
			auto scene{ MakeScene(checker, kFar) };
			scene.reactive = &reactive;
			results.push_back(RunFrame(scene, 0.0f));
		}
		float worst{ 0.0f };
		for (size_t i{ 0 }; i < results[0].rgba.size(); ++i)
		{
			worst = (std::max)(worst, std::abs(results[0].rgba[i] - results[1].rgba[i]));
		}
		EXPECT_LT(worst, 2.0e-3f) << "reactive = 1 なのに履歴が混ざっている";
	}

	TEST_F(TemporalAntiAliasingTest, BrightUniformImageIsNotClamped)
	{
		// 露出後 3 万の一様な画像(太陽の円盤などを想定)。可逆トーンマップの往復で頭打ちにならない(後段のブルームへ届く)。
		const auto scene{ MakeScene([](float, float) { return 30000.0f; }, kFar) };
		Image last{};
		for (uint32_t i{ 0 }; i < 8; ++i)
		{
			last = RunFrame(scene, 0.25f);
		}
		float worstRelative{ 0.0f };
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const size_t i{ (static_cast<size_t>(y) * kSize + x) * 4 };
				for (uint32_t c{ 0 }; c < 3; ++c)
				{
					ASSERT_TRUE(std::isfinite(last.rgba[i + c])) << "NaN / Inf(" << x << ", " << y << ")"; // max の集計は NaN を素通しする
				}
				worstRelative = (std::max)(worstRelative, std::abs(last.Luma(x, y) - 30000.0f) / 30000.0f);
			}
		}
		EXPECT_LT(worstRelative, 0.01f) << "明るい一様な画像が切り詰められた";
	}

	TEST_F(TemporalAntiAliasingTest, ExtremeHdrStaysFiniteAndNonNegative)
	{
		// fp16 の上限近くの点が点滅する(フレームごとに位置も変わる)。出力は有限・非負。
		for (uint32_t i{ 0 }; i < 12; ++i)
		{
			const float spot{ static_cast<float>(16 + (i * 7) % 96) };
			const auto scene{ MakeScene([spot, i](float x, float y)
				{ return (i % 2 == 0 && std::abs(x - spot) < 1.0f && std::abs(y - spot) < 1.0f) ? 60000.0f : 0.0f; }, kFar) };
			const Image image{ RunFrame(scene, 1.0f) };
			for (const float v : image.rgba)
			{
				ASSERT_TRUE(std::isfinite(v)) << "NaN / Inf(フレーム " << i << ")";
				ASSERT_GE(v, 0.0f) << "負の値(フレーム " << i << ")";
			}
		}
	}
}
