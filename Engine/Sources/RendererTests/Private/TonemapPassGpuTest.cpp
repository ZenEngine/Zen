// TonemapPass(ACES 2.0 経路)を実 GPU で実行し、LDR 出力を CPU リファレンス(aces2::Apply + sRGB OETF)と
// 突き合わせる。検証対象は GPU 固有の配線: パラメータ raw バッファ(Upload 常駐 SRV)の Load<T> レイアウト、
// 表の索引、パス定数(acesParamsIndex)、露出フォールバック。シェーダの数式自体は
// Aces2OutputTransformTest(Slang CPU ターゲット)が担う。
#include "Post/Aces2OutputTransform.h"
#include "Post/TonemapPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

namespace zen::test
{
	namespace
	{
		// IEEE half ⇄ float(テスト内ローカル。入力は half に丸めてから CPU 参照へ渡すので誤差源にならない)。
		uint16_t FloatToHalfRounded(float value)
		{
			uint32_t f{}; std::memcpy(&f, &value, 4);
			const uint32_t sign{ (f >> 16) & 0x8000u };
			int32_t exp{ static_cast<int32_t>((f >> 23) & 0xFF) - 127 + 15 };
			uint32_t mant{ f & 0x7FFFFFu };
			if (exp <= 0) { return static_cast<uint16_t>(sign); } // 非正規化は 0 扱い(テスト入力に無い)
			if (exp >= 31) { return static_cast<uint16_t>(sign | 0x7C00u); }
			// 丸め(最近接)。
			uint32_t half{ sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13) };
			if ((mant & 0x1FFFu) > 0x1000u || ((mant & 0x1FFFu) == 0x1000u && (half & 1u))) { ++half; }
			return static_cast<uint16_t>(half);
		}
		float HalfToFloat(uint16_t h)
		{
			const uint32_t sign{ (static_cast<uint32_t>(h) & 0x8000u) << 16 };
			const uint32_t exp{ (h >> 10) & 0x1Fu };
			const uint32_t mant{ static_cast<uint32_t>(h) & 0x3FFu };
			uint32_t f{};
			if (exp == 0) { f = sign; }
			else if (exp == 31) { f = sign | 0x7F800000u | (mant << 13); }
			else { f = sign | ((exp + 127 - 15) << 23) | (mant << 13); }
			float out{}; std::memcpy(&out, &f, 4);
			return out;
		}
		float LinearToSrgb(float c)
		{
			c = std::clamp(c, 0.0f, 1.0f);
			return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
		}

		class TonemapPassGpuTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::Full, .rootSignature = zen::MakeGlobalRootSignatureDesc() });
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
				if (!_device) { return; }
				_device->WaitIdle();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};
	}

	// 64x4 の HDR パッチ(無彩色ランプ・原色・混色・高輝度)を ACES 2.0 でトーンマップし、
	// 8bit sRGB 出力を CPU 参照と ±2/255 で比較する。
	TEST_F(TonemapPassGpuTest, Aces2MatchesCpuReference)
	{
		constexpr uint32_t kWidth{ 64 };  // B8G8R8A8 × 64 = 256B = リードバック行ピッチ整列
		constexpr uint32_t kHeight{ 4 };
		constexpr uint32_t kRowPitch{ kWidth * 4 };

		// ---- 入力パターン(float → half 丸め済みの値を CPU 参照へも渡す)。 ----
		std::vector<Vector3f> inputs(kWidth * kHeight);
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				const float t{ static_cast<float>(x) / static_cast<float>(kWidth - 1) };
				Vector3f v{};
				switch (y)
				{
				case 0: v = Vector3f{ t * t * 4.0f, t * t * 4.0f, t * t * 4.0f }; break;               // 無彩色ランプ 0..4
				case 1: v = Vector3f{ 2.0f * t, 0.05f, 0.02f }; break;                                     // 赤系
				case 2: v = Vector3f{ 0.1f, 0.5f * t + 0.05f, 1.5f * (1.0f - t) }; break;                 // 緑⇄青
				default: v = Vector3f{ 0.8f * t + 0.1f, 0.5f * t + 0.05f, 0.4f * t + 0.05f }; break;      // 肌色系ランプ
				}
				const auto q{ [](float f) { return HalfToFloat(FloatToHalfRounded(f)); } };
				inputs[y * kWidth + x] = Vector3f{ q(v.GetX()), q(v.GetY()), q(v.GetZ()) };
			}
		}

		// ---- HDR ソース(RGBA16F)を上げる。 ----
		rhi::TextureCreateDesc srcDesc{};
		srcDesc.width = kWidth;
		srcDesc.height = kHeight;
		srcDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		srcDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
		srcDesc.debugName = u8"TonemapTestHdr";
		const rhi::TextureHandle hdr{ _device->CreateTexture(srcDesc) };
		{
			const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(hdr, 0) };
			const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
				.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"TonemapTestStaging" }) };
			uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
			for (uint32_t y{ 0 }; y < kHeight; ++y)
			{
				for (uint32_t x{ 0 }; x < kWidth; ++x)
				{
					const Vector3f& v{ inputs[y * kWidth + x] };
					const uint16_t texel[4]{ FloatToHalfRounded(v.GetX()), FloatToHalfRounded(v.GetY()), FloatToHalfRounded(v.GetZ()), FloatToHalfRounded(1.0f) };
					std::memcpy(mapped + static_cast<size_t>(y) * layout.rowPitchInBytes + x * 8, texel, 8);
				}
			}
			rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
			context->TextureLayoutBarrier({ .texture = hdr, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
			context->CopyBufferToTexture(hdr, 0, 0, staging, 0);
			context->TextureLayoutBarrier({ .texture = hdr, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
			rhi::CommandContext* contexts[]{ context };
			_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
			_device->DestroyBuffer(staging);
		}

		const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kRowPitch * kHeight,
			.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"TonemapTestReadback" }) };

		// ---- ACES 2.0 を明示(既定と同じだが CVar 状態に依存しない)。 ----
		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.Tonemap 2");
		auto params{ std::make_unique<aces2::Params>() };
		aces2::BuildParams(*params);

		// 画素ごとの評価と 3D LUT(r.Tonemap.Lut 65。HdrOutput.md §13)を同じ入力・同じ許容(±2/255)で比べる。
		// 格子の粗さの実測(2026-11-09): 33³ = 最大 12/255・49³ = 5/255・65³ = 1/255(彩度の高い赤・青でガマット圧縮の非線形が効く)。
		struct Config { const char8_t* lutCommand; int32_t tolerance; const char* label; };
		const Config configs[]{ { u8"r.Tonemap.Lut 0", 2, "per-pixel" }, { u8"r.Tonemap.Lut 65", 2, "LUT 65" } };
		for (const Config& config : configs)
		{
		(void)console.Execute(config.lutCommand);
		{
			TonemapPass tonemap{ *_device, *_shaders, *_psoCache };
			constexpr float kManualExposure{ 1.0f }; // 自動露出バッファ無し = マニュアル露出 1.0

			_device->BeginFrame();
			RenderGraph graph{ *_device, *_pool };
			const RGTextureHandle rgHdr{ graph.ImportTexture(u8"TonemapTestHdr", hdr, _device->GetTextureDesc(hdr),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle ldr{ tonemap.AddPass(graph, rgHdr, kWidth, kHeight, RGBufferHandle{}, kManualExposure) };

			struct ReadbackData { RGTextureSRV ldr{}; };
			const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"TonemapTestReadback", readback,
				rhi::BufferDesc{ .sizeInBytes = kRowPitch * kHeight, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
				rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
			graph.AddComputePass<ReadbackData>(u8"TonemapTestReadbackCopy",
				[&](ComputePassBuilder& builder, ReadbackData& data)
				{
					data.ldr = builder.Read(graph.CreateSRV(ldr), rhi::PipelineAccess::CopySrc);
					(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
				},
				[readback, ldr](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
				{
					ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(ldr), 0, 0);
				});

			graph.Compile();
			_device->WaitCpu(graph.Execute());
			_device->EndFrame();
			_device->WaitIdle();
		}

		// ---- CPU 参照と比較(B8G8R8A8 = 8bit sRGB)。 ----
		const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
		int worst{ 0 };
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				const Vector3f& in{ inputs[y * kWidth + x] };
				const Vector3f lin{ aces2::Apply(*params, in) };
				const int expected[3]{
					static_cast<int>(std::lround(LinearToSrgb(lin.GetX()) * 255.0f)),
					static_cast<int>(std::lround(LinearToSrgb(lin.GetY()) * 255.0f)),
					static_cast<int>(std::lround(LinearToSrgb(lin.GetZ()) * 255.0f)) };
				const uint8_t* texel{ mapped + y * kRowPitch + x * 4 }; // BGRA
				const int actual[3]{ texel[2], texel[1], texel[0] };
				for (int c{ 0 }; c < 3; ++c)
				{
					const int d{ std::abs(actual[c] - expected[c]) };
					worst = (std::max)(worst, d);
					EXPECT_LE(d, config.tolerance) << config.label << " px(" << x << "," << y << ") ch" << c << " in=(" << in.GetX() << "," << in.GetY() << "," << in.GetZ()
						<< ") expected=" << expected[c] << " actual=" << actual[c];
				}
			}
		}
		std::printf("[Tonemap GPU] ACES 2.0 (%s) vs CPU reference: worst |diff| = %d / 255\n", config.label, worst);
		}
		(void)console.Execute(u8"r.Tonemap.Lut 0");

		_device->DestroyBuffer(readback);
		_device->DestroyTexture(hdr);
	}
}
