#include <ZnRenderCore/ShaderConstantSlot.h>
#include "Post/DepthOfFieldPass.h"
#include "Post/AutoExposurePass.h"
#include "Post/BloomPass.h"
#include "Post/TonemapPass.h"
#include "Post/MotionBlurPass.h"
#include "Post/SeparateTranslucencyCompositePass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// DOF / モーションブラー(Docs/Design/PostProcessDofMotionBlur.md)の実 GPU 検証。
// 解析的な入力(白黒の縦エッジ / 細い縦線)を合成し、
//  - DOF: 合焦外の深度ではエッジが広がり、合焦深度では入力と一致する(バイパス)
//  - MB : 一様速度で線がその方向へ流れる。静止(velocity 0 + 恒等再投影)なら入力と一致する
// ことを見る。検証レイヤのエラーがないことも確認する。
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
			if (exponent != 0 && exponent != 31)
			{
				bits |= ((exponent + 127 - 15) << 23) | (mantissa << 13);
			}
			float f{};
			std::memcpy(&f, &bits, sizeof(f));
			return f;
		}

		class PostProcessPassTest : public ::testing::Test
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
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const rhi::TextureHandle texture : _textures)
				{
					_device->DestroyTexture(texture);
				}
				for (const rhi::BufferHandle buffer : _buffers)
				{
					_device->DestroyBuffer(buffer);
				}
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::TextureHandle CreateFilled(rhi::TextureFormat format, const char8_t* name,
				const void* texels, uint32_t bytesPerPixel)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kSize;
				desc.height = kSize;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload,
					.debugName = u8"PostTestStaging" }) };
				uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					std::memcpy(mapped + y * layout.rowPitchInBytes,
						static_cast<const uint8_t*>(texels) + static_cast<size_t>(y) * kSize * bytesPerPixel,
						static_cast<size_t>(kSize) * bytesPerPixel);
				}
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture,
					.before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvCompute });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				_textures.push_back(texture);
				return texture;
			}

			/** 定数深度(reverse-Z = near / viewZ)の R32F。 */
			[[nodiscard]] rhi::TextureHandle CreateDepth(const char8_t* name, float viewZ)
			{
				std::vector<float> data(static_cast<size_t>(kSize) * kSize, kNear / viewZ);
				return CreateFilled(rhi::TextureFormat::R32_Float, name, data.data(), 4);
			}

			/** 列 [x0, x1) が白、他は黒の RGBA16F。 */
			[[nodiscard]] rhi::TextureHandle CreateColumns(const char8_t* name, uint32_t x0, uint32_t x1)
			{
				std::vector<uint16_t> data(static_cast<size_t>(kSize) * kSize * 4);
				for (uint32_t y{ 0 }; y < kSize; ++y)
				{
					for (uint32_t x{ 0 }; x < kSize; ++x)
					{
						const float v{ (x >= x0 && x < x1) ? 1.0f : 0.0f };
						uint16_t* px{ &data[(static_cast<size_t>(y) * kSize + x) * 4] };
						px[0] = px[1] = px[2] = FloatToHalf(v);
						px[3] = FloatToHalf(1.0f);
					}
				}
				return CreateFilled(rhi::TextureFormat::R16G16B16A16_Float, name, data.data(), 8);
			}

			[[nodiscard]] rhi::TextureHandle CreateVelocity(const char8_t* name, float vx, float vy)
			{
				std::vector<uint16_t> data(static_cast<size_t>(kSize) * kSize * 2);
				for (size_t i{ 0 }; i < static_cast<size_t>(kSize) * kSize; ++i)
				{
					data[i * 2 + 0] = FloatToHalf(vx);
					data[i * 2 + 1] = FloatToHalf(vy);
				}
				return CreateFilled(rhi::TextureFormat::R16G16_Float, name, data.data(), 4);
			}

			[[nodiscard]] rhi::BufferHandle CreateReadback()
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = kRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
					.debugName = u8"PostTestReadback" }) };
				_buffers.push_back(buffer);
				return buffer;
			}

			/** 静止カメラの RenderView(透視・PerView 定数を transient に積む)。 */
			void SetupView(RenderView& view, uint32_t frame)
			{
				view.SetDimensions(kSize, kSize);
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(1.0471976f, 1.0f, kNear) };
				view.SetViewTransforms(Matrix44f::Identity, viewToClip);
				view.SetNearPlane(kNear);
				view.SetPrevViewProj(view.GetViewProj());
				view.SetFrameIndex(frame);
				PerViewConstants perView{};
				perView.viewProj = view.GetViewProj();
				perView.invViewProj = view.GetViewProj().InverseFast();
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = frame;
				const rhi::TransientAllocation viewConstants{ _device->AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);
			}

			void AddReadback(RenderGraph& graph, RGTextureHandle source, rhi::BufferHandle readback)
			{
				struct ReadbackData { RGTextureSRV source{}; };
				const RGBufferHandle handle{ graph.ImportBuffer(u8"PostTestReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst,
						.memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				graph.AddComputePass<ReadbackData>(u8"PostTestReadbackCopy",
					[&](ComputePassBuilder& builder, ReadbackData& data)
					{
						data.source = builder.Read(graph.CreateSRV(source), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(handle, rhi::PipelineAccess::CopyDst);
					},
					[readback, source](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(source), 0, 0);
					});
			}

			[[nodiscard]] float ReadLuma(rhi::BufferHandle readback, uint32_t px, uint32_t py) const
			{
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				const uint16_t* texel{ reinterpret_cast<const uint16_t*>(mapped + py * kRowPitch + px * 8) };
				return (HalfToFloat(texel[0]) + HalfToFloat(texel[1]) + HalfToFloat(texel[2])) / 3.0f;
			}

			[[nodiscard]] RGTextureHandle Import(RenderGraph& graph, const char8_t* name, rhi::TextureHandle texture) const
			{
				return graph.ImportTexture(name, texture, _device->GetTextureDesc(texture),
					rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
			}

			static constexpr uint32_t kRowPitch{ kSize * 8 };
			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::vector<rhi::TextureHandle> _textures{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	TEST_F(PostProcessPassTest, DepthOfFieldBlursOutOfFocusEdgeAndKeepsFocusSharp)
	{
		// 左半分白・右半分黒。深度は一様(合焦外 = 50m / 合焦 = 5m)。
		const rhi::TextureHandle color{ CreateColumns(u8"DofTestColor", 0, kSize / 2) };
		const rhi::TextureHandle farDepth{ CreateDepth(u8"DofTestDepthFar", 50.0f) };
		const rhi::TextureHandle focusDepth{ CreateDepth(u8"DofTestDepthFocus", 5.0f) };
		const rhi::BufferHandle readbackFar{ CreateReadback() };
		const rhi::BufferHandle readbackFocus{ CreateReadback() };

		DepthOfFieldParams settings{};
		settings.amount = 1.0f;
		settings.focusDistance = 5.0f;
		settings.fStop = 1.4f;
		settings.focalLengthMm = 85.0f;
		settings.maxCocPixels = 24.0f;
		// 期待 CoC(50m): (85²/1.4)/(5000−85) · (50−5)/50 · 128/36 ≈ 1.05 mm/unit · 0.9 · 3.56 ≈ 3.4 px … 上限内で非ゼロ。
		// 全解像度で 3px 級のボケなら 半解像度 gather(半径 ≈1.7px)+ 合成で 2..3px 幅の遷移ができる。
		const float cocFar{ DepthOfFieldPass::ComputeCocScalePixels(settings, kSize) * (50.0f - 5.0f) / 50.0f };
		EXPECT_GT(cocFar, 2.0f) << "テスト条件: 50m は明確に合焦外(CoC=" << cocFar << "px)";

		DepthOfFieldPass dof{ *_device, *_shaders, *_psoCache };
		HistoryTexture farHistory{ *_device, u8"DofTestFarHistory", rhi::PipelineAccess::SrvCompute };
		HistoryTexture nearHistory{ *_device, u8"DofTestNearHistory", rhi::PipelineAccess::SrvCompute };
		uint32_t frameCounter{ 0 };
		// 同じ入力で 3 フレーム回す(履歴あり = テンポラル蓄積の経路)。静止入力なので蓄積後も同じ答えであること。
		const auto run = [&](rhi::TextureHandle depth, rhi::BufferHandle readback)
		{
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				_device->BeginFrame();
				RenderView view{};
				SetupView(view, frameCounter);
				RenderGraph graph{ *_device, *_pool };
				DepthOfFieldInputs inputs{};
				inputs.sceneColor = Import(graph, u8"DofTestColor", color);
				inputs.sceneDepth = Import(graph, u8"DofTestDepth", depth);
				inputs.farHistory = &farHistory;
				inputs.nearHistory = &nearHistory;
				const RGTextureHandle out{ dof.AddPasses(graph, inputs, settings, view, false) };
				ASSERT_TRUE(out.IsValid());
				ASSERT_NE(out, inputs.sceneColor) << "有効時は新しいテクスチャを返す";
				AddReadback(graph, out, readback);
				graph.Compile();
				_device->WaitCpu(graph.Execute());
				_device->EndFrame();
				++frameCounter;
			}
			farHistory.Invalidate();
			nearHistory.Invalidate();
		};
		run(farDepth, readbackFar);
		run(focusDepth, readbackFocus);
		_device->WaitIdle();

		constexpr uint32_t kRow{ kSize / 2 };
		// ---- 合焦: 入力と一致(白 1 / 黒 0、エッジは 1px で切り替わる)。 ----
		EXPECT_NEAR(ReadLuma(readbackFocus, kSize / 2 - 2, kRow), 1.0f, 0.02f);
		EXPECT_NEAR(ReadLuma(readbackFocus, kSize / 2 + 1, kRow), 0.0f, 0.02f);
		// ---- 合焦外: エッジの両側が中間値になる(ボケが広がる)。遠い場所はそのまま。 ----
		const float leftNear{ ReadLuma(readbackFar, kSize / 2 - 2, kRow) };
		const float rightNear{ ReadLuma(readbackFar, kSize / 2 + 1, kRow) };
		EXPECT_LT(leftNear, 0.97f) << "エッジ左は黒が混ざる";
		EXPECT_GT(rightNear, 0.03f) << "エッジ右は白が混ざる";
		EXPECT_NEAR(ReadLuma(readbackFar, 8, kRow), 1.0f, 0.03f) << "エッジから遠い白はそのまま";
		EXPECT_NEAR(ReadLuma(readbackFar, kSize - 8, kRow), 0.0f, 0.03f) << "エッジから遠い黒はそのまま";
		// エネルギー保存(行の総和がほぼ不変)。
		float sumFar{ 0.0f };
		float sumFocus{ 0.0f };
		for (uint32_t x{ 0 }; x < kSize; ++x)
		{
			sumFar += ReadLuma(readbackFar, x, kRow);
			sumFocus += ReadLuma(readbackFocus, x, kRow);
		}
		EXPECT_NEAR(sumFar, sumFocus, sumFocus * 0.03f) << "ボケで明るさが増減しない";
	}

	// 輝点 scatter: 黒地に 2×2 の高輝度点(luma 64)を合焦外(CoC ≈ 3.4px 全解像度)に置く。
	// 残差が間接 draw のスプライトでボケ形状の面積へ広がり、中心が下がって周囲に光が出る。総エネルギーは保存。
	TEST_F(PostProcessPassTest, DepthOfFieldScattersBrightSpotIntoBokeh)
	{
		std::vector<uint16_t> data(static_cast<size_t>(kSize) * kSize * 4);
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				const bool spot{ (x == 64 || x == 65) && (y == 64 || y == 65) };
				uint16_t* px{ &data[(static_cast<size_t>(y) * kSize + x) * 4] };
				px[0] = px[1] = px[2] = FloatToHalf(spot ? 64.0f : 0.0f);
				px[3] = FloatToHalf(1.0f);
			}
		}
		const rhi::TextureHandle color{ CreateFilled(rhi::TextureFormat::R16G16B16A16_Float, u8"DofSpotColor", data.data(), 8) };
		const rhi::TextureHandle depth{ CreateDepth(u8"DofSpotDepth", 50.0f) };
		const rhi::BufferHandle readback{ CreateReadback() };

		DepthOfFieldParams settings{};
		settings.amount = 1.0f;
		settings.focusDistance = 5.0f;
		settings.fStop = 1.4f;
		settings.focalLengthMm = 85.0f;
		settings.scatterThreshold = 2.0f;
		settings.temporalBlend = 0.0f;
		settings.bladeCount = 6;

		DepthOfFieldPass dof{ *_device, *_shaders, *_psoCache };
		_device->BeginFrame();
		{
			RenderView view{};
			SetupView(view, 0);
			RenderGraph graph{ *_device, *_pool };
			DepthOfFieldInputs inputs{};
			inputs.sceneColor = Import(graph, u8"DofSpotColor", color);
			inputs.sceneDepth = Import(graph, u8"DofSpotDepth", depth);
			const RGTextureHandle out{ dof.AddPasses(graph, inputs, settings, view, false) };
			AddReadback(graph, out, readback);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
		}
		_device->EndFrame();
		_device->WaitIdle();

		const float center{ ReadLuma(readback, 64, 64) };
		const float ring{ ReadLuma(readback, 66, 64) }; // 中心から 2px(半解像度 1px。CoC 半径内)
		const float farAway{ ReadLuma(readback, 80, 64) };
		EXPECT_LT(center, 64.0f * 0.9f) << "輝点の中心が広がって下がる(center=" << center << ")";
		EXPECT_GT(ring, 0.05f) << "周囲へ光が広がる(ring=" << ring << ")";
		EXPECT_NEAR(farAway, 0.0f, 0.01f) << "CoC の外は暗いまま";
		double sum{ 0.0 };
		for (uint32_t y{ 48 }; y < 80; ++y)
		{
			for (uint32_t x{ 48 }; x < 80; ++x)
			{
				sum += ReadLuma(readback, x, y);
			}
		}
		EXPECT_NEAR(sum, 4.0 * 64.0, 4.0 * 64.0 * 0.35) << "総エネルギーがおおむね保存(sum=" << sum << ")";
	}

	TEST_F(PostProcessPassTest, MotionBlurSmearsAlongVelocityAndKeepsStaticSharp)
	{
		// 列 60..68 の細い白線。速度は一様 +X(UV 0.125 = 16px)。
		constexpr uint32_t kLine0{ 60 };
		constexpr uint32_t kLine1{ 68 };
		const rhi::TextureHandle color{ CreateColumns(u8"MbTestColor", kLine0, kLine1) };
		const rhi::TextureHandle depth{ CreateDepth(u8"MbTestDepth", 10.0f) };
		const rhi::TextureHandle moving{ CreateVelocity(u8"MbTestVelocityMoving", 0.125f, 0.0f) };
		const rhi::TextureHandle still{ CreateVelocity(u8"MbTestVelocityStill", 0.0f, 0.0f) };
		const rhi::BufferHandle readbackMoving{ CreateReadback() };
		const rhi::BufferHandle readbackStill{ CreateReadback() };

		MotionBlurParams settings{};
		settings.amount = 1.0f;
		settings.shutterFraction = 1.0f; // 16px 流す
		settings.maxRadiusPixels = 20.0f;
		settings.sampleCount = 16;

		MotionBlurPass motionBlur{ *_device, *_shaders, *_psoCache };
		const auto run = [&](rhi::TextureHandle velocity, rhi::BufferHandle readback, uint32_t frame)
		{
			_device->BeginFrame();
			RenderView view{};
			SetupView(view, frame);
			RenderGraph graph{ *_device, *_pool };
			MotionBlurInputs inputs{};
			inputs.sceneColor = Import(graph, u8"MbTestColor", color);
			inputs.sceneDepth = Import(graph, u8"MbTestDepth", depth);
			inputs.velocity = Import(graph, u8"MbTestVelocity", velocity);
			const RGTextureHandle out{ motionBlur.AddPasses(graph, inputs, settings, view, false) };
			ASSERT_TRUE(out.IsValid());
			ASSERT_NE(out, inputs.sceneColor);
			AddReadback(graph, out, readback);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			_device->EndFrame();
		};
		run(moving, readbackMoving, 0);
		run(still, readbackStill, 1);
		_device->WaitIdle();

		constexpr uint32_t kRow{ kSize / 2 };
		// ---- 静止(velocity 0・恒等再投影 = カメラ再投影も 0): 入力と一致。 ----
		EXPECT_NEAR(ReadLuma(readbackStill, kLine0 + 4, kRow), 1.0f, 0.02f);
		EXPECT_NEAR(ReadLuma(readbackStill, kLine0 - 4, kRow), 0.0f, 0.02f);
		EXPECT_NEAR(ReadLuma(readbackStill, kLine1 + 4, kRow), 0.0f, 0.02f);
		// ---- 移動: 線の中心は薄まり、±16px 以内の周囲に白が広がる(両側 = 露光中の位置の平均)。 ----
		const float center{ ReadLuma(readbackMoving, (kLine0 + kLine1) / 2, kRow) };
		const float right8{ ReadLuma(readbackMoving, kLine1 + 8, kRow) };
		const float left8{ ReadLuma(readbackMoving, kLine0 - 8, kRow) };
		const float far40{ ReadLuma(readbackMoving, kLine1 + 40, kRow) };
		EXPECT_LT(center, 0.9f) << "線の中心が薄まる(center=" << center << ")";
		EXPECT_GT(right8, 0.05f) << "進行方向へ滲む(right8=" << right8 << ")";
		EXPECT_GT(left8, 0.05f) << "逆側にも滲む(シャッター区間の対称)(left8=" << left8 << ")";
		EXPECT_NEAR(far40, 0.0f, 0.01f) << "半径外は変化なし";
		// エネルギー保存(行の総和がほぼ不変)。
		float sumMoving{ 0.0f };
		float sumStill{ 0.0f };
		for (uint32_t x{ 0 }; x < kSize; ++x)
		{
			sumMoving += ReadLuma(readbackMoving, x, kRow);
			sumStill += ReadLuma(readbackStill, x, kRow);
		}
		EXPECT_NEAR(sumMoving, sumStill, sumStill * 0.15f) << "ブラーで明るさが大きく増減しない";
	}

	// 分離半透明の合成(TranslucencyPass.md §10): scene × layer.a + layer.rgb。層のクリア値 (0,0,0,1) の画素は scene を素通しし、
	// 透過率 0.5 の画素は背景が半分残る。scene の alpha は素通し。
	TEST_F(PostProcessPassTest, SeparateTranslucencyCompositeBlendsLayerOverScene)
	{
		constexpr uint32_t kLine0{ 60 };
		constexpr uint32_t kLine1{ 68 };
		const rhi::TextureHandle scene{ CreateColumns(u8"StTestScene", kLine0, kLine1) }; // 列 [60,68) が白・他は黒(alpha 1)
		// 層: 上半分 = クリア値(0,0,0,1)= 何も描かれていない / 下半分 = premultiplied (0.25,0.25,0.25) + 透過率 0.5。
		std::vector<uint16_t> layerData(static_cast<size_t>(kSize) * kSize * 4);
		for (uint32_t y{ 0 }; y < kSize; ++y)
		{
			const bool drawn{ y >= kSize / 2 };
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				uint16_t* px{ &layerData[(static_cast<size_t>(y) * kSize + x) * 4] };
				px[0] = px[1] = px[2] = FloatToHalf(drawn ? 0.25f : 0.0f);
				px[3] = FloatToHalf(drawn ? 0.5f : 1.0f);
			}
		}
		const rhi::TextureHandle layer{ CreateFilled(rhi::TextureFormat::R16G16B16A16_Float, u8"StTestLayer", layerData.data(), 8) };
		const rhi::BufferHandle readback{ CreateReadback() };

		SeparateTranslucencyCompositePass composite{ *_device, *_shaders, *_psoCache };
		{
			_device->BeginFrame();
			RenderGraph graph{ *_device, *_pool };
			const RGTextureHandle sceneHandle{ Import(graph, u8"StTestScene", scene) };
			const RGTextureHandle layerHandle{ Import(graph, u8"StTestLayer", layer) };
			const RGTextureHandle out{ composite.AddPass(graph, sceneHandle, layerHandle, kSize, kSize) };
			ASSERT_TRUE(out.IsValid());
			ASSERT_NE(out, sceneHandle) << "新しいテクスチャへ合成する(ポストの出力は RTV が無い = コンピュート)";
			AddReadback(graph, out, readback);
			graph.Compile();
			_device->WaitCpu(graph.Execute());
			_device->EndFrame();
		}
		_device->WaitIdle();

		constexpr uint32_t kRowClear{ kSize / 4 };     // 層が描かれていない行
		constexpr uint32_t kRowDrawn{ kSize * 3 / 4 }; // 層が描かれた行
		// 未描画の行 = scene 素通し。
		EXPECT_NEAR(ReadLuma(readback, kLine0 + 4, kRowClear), 1.0f, 0.01f);
		EXPECT_NEAR(ReadLuma(readback, kLine0 - 4, kRowClear), 0.0f, 0.01f);
		// 描画された行 = scene × 0.5 + 0.25: 白の列は 0.75、黒の列は 0.25。
		EXPECT_NEAR(ReadLuma(readback, kLine0 + 4, kRowDrawn), 0.75f, 0.01f);
		EXPECT_NEAR(ReadLuma(readback, kLine0 - 4, kRowDrawn), 0.25f, 0.01f);
		// scene の alpha(1)は素通し(層の透過率で置き換えない)。
		{
			const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
			const uint16_t* texel{ reinterpret_cast<const uint16_t*>(mapped + kRowDrawn * kRowPitch + (kLine0 + 4) * 8) };
			EXPECT_NEAR(HalfToFloat(texel[3]), 1.0f, 0.01f);
		}
	}

	// 実パイプラインで r.DOF 2 / r.MotionBlur 2(強制 On)を回し、検証レイヤのエラーがなく画像が有限であることを見る
	// (空シーン + 太陽。TAA Off なので velocity はモーションブラー側のフォールバックで作られる経路)。
	TEST(PostProcessPipeline, DofAndMotionBlurRunWithoutValidationErrors)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::DebugLayer, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		device->ClearValidationMessages();
		{
			RenderSystem system{ std::move(device) };
			RenderScene scene{ system };
			RenderGraphResourcePool pool{ system.GetDevice() };
			TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"PostProcessPipelineTest" } };

			ConsoleRegistry& console{ ConsoleRegistry::Get() };
			(void)console.Execute(u8"r.VisBuffer 1");
			(void)console.Execute(u8"r.AA 0");
			(void)console.Execute(u8"r.VolumetricClouds 0");
			(void)console.Execute(u8"r.VolumetricFog 0");
			(void)console.Execute(u8"r.AutoExposure 0");
			(void)console.Execute(u8"r.SSR 0");

			GpuDirectionalLight sun{};
			sun.intensity = 4.0f;
			sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
			sun.direction[0] = 0.3f;
			sun.direction[1] = -0.8f;
			sun.direction[2] = 0.5f;
			(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);

			constexpr uint32_t kWidth{ 320 };
			constexpr uint32_t kHeight{ 180 };
			const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
				Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(3.14159265f), Vector3f{ 0.0f, 2.0f, -2.0f }) };
			const Matrix44f worldToView{ cameraToWorld.InverseFast() };
			const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
				1.0471976f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
			constexpr uint32_t kPitch{ (kWidth * 4 + 255) & ~255u }; // 出力は BGRA8(LDR)
			constexpr uint32_t kFrameBytes{ kPitch * kHeight };
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({
				.sizeInBytes = kFrameBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback,
				.debugName = u8"PostProcessReadback" }) };

			// 構成: 0 = 両方 Off(基準) 1 = DOF のみ 2 = MB のみ 3 = 両方
			struct Config { const char8_t* dof; const char8_t* mb; const char* name; };
			const Config configs[]{
				{ u8"r.DOF 0", u8"r.MotionBlur 0", "off" },
				{ u8"r.DOF 2", u8"r.MotionBlur 0", "dof" },
				{ u8"r.DOF 0", u8"r.MotionBlur 2", "mb" },
				{ u8"r.DOF 2", u8"r.MotionBlur 2", "both" } };
			double sums[4]{};
			uint32_t nonFinites[4]{};
			rhi::SyncPoint lastSync{};
			for (uint32_t frame = 0; frame < 4; ++frame)
			{
				(void)console.Execute(configs[frame].dof);
				(void)console.Execute(configs[frame].mb);
				system.GetDevice().BeginFrame();
				system.GetUploads().RetireCompleted();
				system.GetUploads().Flush();

				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetViewTransforms(worldToView, viewToClip);
				view.SetViewId(1);
				view.SetNearPlane(0.1f);
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				view.SetSettings(viewSettings);
				view.SetFrameIndex(frame);

				PerViewConstants perView{};
				perView.viewProj = view.GetViewProj();
				perView.invViewProj = view.GetViewProj().InverseFast();
				perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, -2.0f };
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = frame;
				const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);

				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				const RGTextureHandle color{ system.GetOrCreateViewportPipeline(1).Render(graph, &scene, view, system.GetOrCreateViewState(1)) };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"PostProcessReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = kFrameBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				struct CopyData { RGTextureSRV color{}; };
				graph.AddComputePass<CopyData>(u8"PostProcessImageCopy",
					[&](ComputePassBuilder& builder, CopyData& data)
					{
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, color](const RenderGraphRegistry& registry, const CopyData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
					});
				graph.Compile();
				lastSync = graph.Execute();
				system.GetDevice().EndFrame();
				system.GetDevice().WaitCpu(lastSync);

				const uint8_t* base{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
				for (uint32_t y = 0; y < kHeight; ++y)
				{
					for (uint32_t x = 0; x < kWidth; ++x)
					{
						const uint8_t* px{ base + static_cast<size_t>(y) * kPitch + static_cast<size_t>(x) * 4 };
						for (uint32_t c = 0; c < 3; ++c)
						{
							const float v{ static_cast<float>(px[c]) / 255.0f };
							if (v > 0.999f) { ++nonFinites[frame]; } // 8bit なので NaN は出ない → 飽和画素を数える
							sums[frame] += v;
						}
					}
				}
			}
			system.GetDevice().WaitIdle();
			for (uint32_t i = 0; i < 4; ++i)
			{
				EXPECT_LT(nonFinites[i], static_cast<uint32_t>(kWidth * kHeight)) << configs[i].name << ": 全画素が飽和していない";
				EXPECT_GT(sums[i], 0.0) << configs[i].name << ": 画像が全黒/負でない";
				// 空シーン + 静止カメラ = ボケ/流れがあっても総エネルギーはほぼ不変(±20%)。
				EXPECT_NEAR(sums[i], sums[0], (std::max)(sums[0] * 0.2, 1.0)) << configs[i].name << ": 明るさが基準から大きく外れない";
			}

			(void)console.Execute(u8"r.DOF 1");
			(void)console.Execute(u8"r.MotionBlur 1");
			(void)console.Execute(u8"r.VolumetricFog 1");
			system.GetDevice().DestroyBuffer(readback);
			system.GetDevice().WaitIdle();
			for (const String& message : system.GetDevice().DrainValidationMessages())
			{
				const char* text{ AsChar(message.c_str()) };
				if (std::strstr(text, "WARNING") != nullptr) { continue; }
				ADD_FAILURE() << text;
			}
		}
	}

	// 上書きフラグの立っている項目だけが src へ寄り、立っていない項目と品質項目(フラグを持たない)は動かない。
	TEST(BloomParamsBlend, BlendsOnlyOverriddenFields)
	{
		BloomParams src{};
		src.strength = 1.0f;
		src.radius = 0.25f;
		src.maxMipCount = 2;
		src.karisAverage = false;

		BloomParams dst{};
		const BloomParams defaults{};

		// フラグなし: 何も変わらない
		BloomParams::BlendOverridden(dst, src, 1.0f);
		EXPECT_EQ(dst.strength, defaults.strength);
		EXPECT_EQ(dst.radius, defaults.radius);

		src.override_strength = true;
		BloomParams::BlendOverridden(dst, src, 0.5f);
		EXPECT_FLOAT_EQ(dst.strength, 0.5f * (defaults.strength + src.strength));
		EXPECT_EQ(dst.radius, defaults.radius);

		src.override_radius = true;
		BloomParams::BlendOverridden(dst, src, 1.0f);
		EXPECT_FLOAT_EQ(dst.strength, src.strength);
		EXPECT_FLOAT_EQ(dst.radius, src.radius);
		EXPECT_EQ(dst.maxMipCount, defaults.maxMipCount);
		EXPECT_EQ(dst.karisAverage, defaults.karisAverage);
		// dst 側のフラグは合成で変わらない(フラグを読むのは src 側だけ)
		EXPECT_FALSE(dst.override_strength);
		EXPECT_FALSE(dst.override_radius);
	}

	// Exposure(1 グループ): 演出で動かす項目(モード・Manual EV・補正 EV・適応速度・測光 percentile・EV 範囲)だけが
	// 上書きでき、計測レンジと校正値(フラグなし)は動かない。
	TEST(ExposureParamsBlend, BlendsOnlyOverriddenFields)
	{
		ExposureParams src{};
		src.compensationEV = -2.0f;
		src.speedUp = 9.0f;
		src.minLogLuminance = -14.0f; // フラグなし
		src.middleGray = 0.5f;        // フラグなし

		ExposureParams dst{};
		const ExposureParams defaults{};

		ExposureParams::BlendOverridden(dst, src, 1.0f);
		EXPECT_FLOAT_EQ(dst.compensationEV, defaults.compensationEV);

		src.override_compensationEV = true;
		ExposureParams::BlendOverridden(dst, src, 0.5f);
		EXPECT_FLOAT_EQ(dst.compensationEV, -1.0f); // EV のまま線形
		EXPECT_FLOAT_EQ(dst.speedUp, defaults.speedUp);
		EXPECT_FLOAT_EQ(dst.minLogLuminance, defaults.minLogLuminance);
		EXPECT_FLOAT_EQ(dst.middleGray, defaults.middleGray);
		EXPECT_FALSE(dst.override_compensationEV);

		// フラグと 1 バイトの値が隣り合ってパディングを共有していること(並びを崩すとここが落ちる)。
		EXPECT_EQ(sizeof(BloomParams), 16u);    // flags + karisAverage + pad2 + 4B×3
		EXPECT_EQ(sizeof(ExposureParams), 48u); // flags(9 bit = 2B) + mode(u8) + pad1 + 4B×11
	}

	// Manual の線形露出は補正 EV を含む(UE / O3DE / HDRP と同じく補正はモードに関係なく効く)。+1 EV = 2 倍。
	TEST(ExposureParamsBlend, ManualExposureAppliesCompensation)
	{
		ExposureParams manual{};
		manual.mode = ExposureMode::Manual;
		const float base{ manual.ManualExposure() };
		manual.compensationEV = 1.0f;
		EXPECT_FLOAT_EQ(manual.ManualExposure(), base * 2.0f);
		manual.compensationEV = -1.0f;
		EXPECT_FLOAT_EQ(manual.ManualExposure(), base * 0.5f);
	}
}
