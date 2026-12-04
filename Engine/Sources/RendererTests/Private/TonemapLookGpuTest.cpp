// トーンマップのパスが掛けるカラーグレーディング・ビネット・色収差(Docs/Design/ColorGrading.md)を実 GPU で確かめる。
// グレードは CPU の参照(colorgrade::ApplyColorGradeReference → aces2::Apply → sRGB)と画素ごとに比べ、ビネットは隅だけ暗くなること、
// 色収差は画面の外寄りの白い点で R が外へ・B が内へずれることを見る。既定の TonemapLook では出力が変わらないことも確かめる。
// 演算子の選択(TonemapLook::tonemap)が効くことと、CVar r.Tonemap の強制がそれより優先することも確かめる。
// Bloom の合成(FrameBloom)は、シーンを読んだ直後に lerp(scene, bloom, strength) で混ざることを CPU の参照と比べる。
#include "Post/Aces2OutputTransform.h"
#include "Post/TonemapPass.h"
#include <ZnRenderer/PostProcess/ColorGradeMath.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include "TestCVars.h"
#include <ZnCore/Math/Vector4.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <array>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

namespace zen::test
{
	namespace
	{
		constexpr uint32_t kWidth{ 64 }; // B8G8R8A8 × 64 = 256B = リードバック行ピッチ整列

		uint16_t FloatToHalfRounded(float value)
		{
			uint32_t f{}; std::memcpy(&f, &value, 4);
			const uint32_t sign{ (f >> 16) & 0x8000u };
			const int32_t exp{ static_cast<int32_t>((f >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mant{ f & 0x7FFFFFu };
			if (exp <= 0) { return static_cast<uint16_t>(sign); }
			if (exp >= 31) { return static_cast<uint16_t>(sign | 0x7C00u); }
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
		float Quantize(float value) { return HalfToFloat(FloatToHalfRounded(value)); }
		int32_t ToSrgb8(float c)
		{
			c = std::clamp(c, 0.0f, 1.0f);
			const float s{ c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f };
			return static_cast<int32_t>(std::lround(s * 255.0f));
		}

		class TonemapLookGpuTest : public ::testing::Test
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
				ASSERT_TRUE(_cvars.Set(u8"r.Tonemap", u8"2"));
				_aces = std::make_unique<aces2::Params>();
				aces2::BuildParams(*_aces);
			}

			void TearDown() override
			{
				if (!_device) { return; }
				_device->WaitIdle();
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			/** Bloom の合成の入力(単色の半解像度テクスチャ)。strength 0 = 渡さない。 */
			struct BloomInput final
			{
				Vector3f color{};
				float strength{ 0.0f };
			};

			/** inputs(kWidth × height の Rec.709 リニア)を look でトーンマップし、sRGB 8bit の RGB(行優先)を返す。 */
			[[nodiscard]] std::vector<int32_t> Run(const std::vector<Vector3f>& inputs, const uint32_t height, const TonemapLook& look,
				const BloomInput& bloomInput = {})
			{
				rhi::TextureCreateDesc srcDesc{};
				srcDesc.width = kWidth;
				srcDesc.height = height;
				srcDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
				srcDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				srcDesc.debugName = u8"TonemapLookTestHdr";
				const rhi::TextureHandle hdr{ _device->CreateTexture(srcDesc) };
				{
					const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(hdr, 0) };
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"TonemapLookTestStaging" }) };
					uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
					for (uint32_t y{ 0 }; y < height; ++y)
					{
						for (uint32_t x{ 0 }; x < kWidth; ++x)
						{
							const Vector3f& v{ inputs[y * kWidth + x] };
							const uint16_t texel[4]{ FloatToHalfRounded(v.GetX()), FloatToHalfRounded(v.GetY()), FloatToHalfRounded(v.GetZ()),
								FloatToHalfRounded(1.0f) };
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
				const uint32_t rowPitch{ kWidth * 4 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = rowPitch * height,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"TonemapLookTestReadback" }) };
				{
					TonemapPass tonemap{ *_device, *_shaders, *_psoCache };
					_device->BeginFrame();
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle rgHdr{ graph.ImportTexture(u8"TonemapLookTestHdr", hdr, _device->GetTextureDesc(hdr),
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
					FrameBloom bloom{};
					if (bloomInput.strength > 0.0f)
					{
						// Bloom のピラミッドの最上段の代わり: 半解像度の RGBA16F を単色でクリアする。
						rhi::TextureDesc bloomDesc{};
						bloomDesc.width = kWidth / 2;
						bloomDesc.height = (std::max)(height / 2, 1u);
						bloomDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
						bloomDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
						const RGTextureHandle bloomTexture{ graph.CreateTexture(u8"TonemapLookTestBloom", bloomDesc) };
						struct ClearData { RGTextureHandle output{}; };
						const ClearData& cleared{ graph.AddRasterPass<ClearData>(u8"TonemapLookTestBloomClear",
							[&](RasterPassBuilder& builder, ClearData& data)
							{
								data.output = builder.UseColorTarget(graph.CreateRTV(bloomTexture), rhi::RenderTargetAction::Clear_Store,
									LinearColor{ bloomInput.color.GetX(), bloomInput.color.GetY(), bloomInput.color.GetZ(), 1.0f });
							},
							[](const RenderGraphRegistry&, const ClearData&, rhi::CommandContext&)
							{
							}) };
						bloom = FrameBloom{ cleared.output, bloomInput.strength };
					}
					const RGTextureHandle ldr{ tonemap.AddPass(graph, rgHdr, kWidth, height, RGBufferHandle{}, 1.0f, 0.0f, nullptr, look,
						rhi::TextureFormat::B8G8R8A8_Unorm, OutputDitherSettings{}, bloom) };
					struct ReadbackData { RGTextureSRV ldr{}; };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"TonemapLookTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch * height, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					graph.AddComputePass<ReadbackData>(u8"TonemapLookTestReadbackCopy",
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
				std::vector<int32_t> rgb(static_cast<size_t>(kWidth) * height * 3);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (uint32_t i{ 0 }; i < kWidth * height; ++i)
				{
					const uint8_t* texel{ mapped + i * 4 }; // BGRA
					rgb[i * 3 + 0] = texel[2];
					rgb[i * 3 + 1] = texel[1];
					rgb[i * 3 + 2] = texel[0];
				}
				_device->DestroyBuffer(readback);
				_device->DestroyTexture(hdr);
				return rgb;
			}

			/** CPU 参照: Rec.709 リニア → ACES 2.0 → sRGB 8bit。 */
			[[nodiscard]] std::array<int32_t, 3> Expected(const Vector3f& linear) const
			{
				const Vector3f display{ aces2::Apply(*_aces, linear) };
				return { ToSrgb8(display.GetX()), ToSrgb8(display.GetY()), ToSrgb8(display.GetZ()) };
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<aces2::Params> _aces{};
			ScopedCVars _cvars{};
		};

		[[nodiscard]] std::vector<Vector3f> Ramps(const uint32_t height)
		{
			std::vector<Vector3f> inputs(static_cast<size_t>(kWidth) * height);
			for (uint32_t y{ 0 }; y < height; ++y)
			{
				for (uint32_t x{ 0 }; x < kWidth; ++x)
				{
					const float t{ static_cast<float>(x) / static_cast<float>(kWidth - 1) };
					Vector3f v{};
					switch (y % 4)
					{
					case 0: v = Vector3f{ t * t * 4.0f, t * t * 4.0f, t * t * 4.0f }; break;
					case 1: v = Vector3f{ 2.0f * t, 0.05f, 0.02f }; break;
					case 2: v = Vector3f{ 0.1f, 0.5f * t + 0.05f, 1.5f * (1.0f - t) }; break;
					default: v = Vector3f{ 0.8f * t + 0.1f, 0.5f * t + 0.05f, 0.4f * t + 0.05f }; break;
					}
					inputs[y * kWidth + x] = Vector3f{ Quantize(v.GetX()), Quantize(v.GetY()), Quantize(v.GetZ()) };
				}
			}
			return inputs;
		}
	}

	// 既定の TonemapLook ではグレードもビネットも色収差も掛からない: 出力は ACES 2.0 の CPU 参照と従来と同じ許容(±2/255)で一致する。
	// (変更前のシェーダとの 1 bit 一致は、変更前のバイナリが無いので測れない。既定値で計算を飛ばすことは定数の印 enabled = 0 と
	// 強さ 0 の早期 return で保証し、ColorGradeTest.DefaultParamsAreInactiveAndLeaveColorUnchanged が定数を確かめる。)
	TEST_F(TonemapLookGpuTest, DefaultLookMatchesPlainTonemap)
	{
		const std::vector<Vector3f> inputs{ Ramps(4) };
		const std::vector<int32_t> plain{ Run(inputs, 4, TonemapLook{}) };
		for (uint32_t i{ 0 }; i < kWidth * 4; ++i)
		{
			const std::array<int32_t, 3> expected{ Expected(inputs[i]) };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				EXPECT_LE(std::abs(plain[i * 3 + c] - expected[c]), 2) << "px " << i << " ch " << c;
			}
		}
	}

	// 演算子は設定(TonemapLook::tonemap)から選ばれる: r.Tonemap 0(既定 = 設定に従う)で、設定を GT にした画は r.Tonemap 1 の強制と
	// 同じ・既定の設定(ACES 2.0)の画とは違う。強制(r.Tonemap 2)は設定(GT)より優先する。
	TEST_F(TonemapLookGpuTest, OperatorComesFromSettingsAndCVarForcesIt)
	{
		const std::vector<Vector3f> inputs{ Ramps(4) };
		TonemapLook gtLook{};
		gtLook.tonemap.tonemapOperator = TonemapOperator::Gt;

		ASSERT_TRUE(_cvars.Set(u8"r.Tonemap", u8"0"));
		const std::vector<int32_t> acesBySettings{ Run(inputs, 4, TonemapLook{}) };
		const std::vector<int32_t> gtBySettings{ Run(inputs, 4, gtLook) };
		ASSERT_TRUE(_cvars.Set(u8"r.Tonemap", u8"1"));
		const std::vector<int32_t> gtForced{ Run(inputs, 4, TonemapLook{}) };
		ASSERT_TRUE(_cvars.Set(u8"r.Tonemap", u8"2"));
		const std::vector<int32_t> acesForcedOverGt{ Run(inputs, 4, gtLook) };

		EXPECT_EQ(gtBySettings, gtForced) << "設定の GT と強制の GT が同じ画にならない";
		EXPECT_EQ(acesForcedOverGt, acesBySettings) << "r.Tonemap 2 の強制が設定(GT)より優先していない";
		uint32_t differing{ 0 };
		for (size_t i{ 0 }; i < acesBySettings.size(); ++i)
		{
			differing += acesBySettings[i] != gtBySettings[i] ? 1u : 0u;
		}
		EXPECT_GT(differing, 100u) << "前提: GT と ACES 2.0 は違う画になる(同じなら演算子が切り替わっていない)";
		// 既定(r.Tonemap 0 + 既定の設定)は ACES 2.0 の CPU 参照と一致する = 既定の画は変えていない。
		for (uint32_t i{ 0 }; i < kWidth * 4; ++i)
		{
			const std::array<int32_t, 3> expected{ Expected(inputs[i]) };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				EXPECT_LE(std::abs(acesBySettings[i * 3 + c] - expected[c]), 2) << "px " << i << " ch " << c;
			}
		}
	}

	// Bloom の合成: シーンを読んだ直後(露出と演算子の前)に lerp(scene, bloom, strength) で混ざる。CPU の参照 = 混ぜた色を ACES 2.0 へ。
	// 強さ 0(= 渡さない)の画とは違うことも見る(同じなら Bloom を読んでいない)。
	TEST_F(TonemapLookGpuTest, BloomIsBlendedIntoSceneBeforeTonemap)
	{
		const std::vector<Vector3f> inputs{ Ramps(4) };
		const BloomInput bloomInput{ Vector3f{ 1.0f, 0.5f, 0.25f }, 0.25f }; // half で正確に表せる値
		const std::vector<int32_t> plain{ Run(inputs, 4, TonemapLook{}) };
		const std::vector<int32_t> withBloom{ Run(inputs, 4, TonemapLook{}, bloomInput) };
		uint32_t differing{ 0 };
		for (uint32_t i{ 0 }; i < kWidth * 4; ++i)
		{
			const Vector3f mixed{ inputs[i] + (bloomInput.color - inputs[i]) * bloomInput.strength };
			const std::array<int32_t, 3> expected{ Expected(mixed) };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				EXPECT_LE(std::abs(withBloom[i * 3 + c] - expected[c]), 2) << "px " << i << " ch " << c;
				differing += withBloom[i * 3 + c] != plain[i * 3 + c] ? 1u : 0u;
			}
		}
		EXPECT_GT(differing, 100u) << "Bloom を渡した画と渡さない画が同じ = 合成されていない";
	}

	// グレード(ホワイトバランス + 4 本のホイール + コントラスト・彩度・色相)を CPU の参照と画素ごとに比べる。
	TEST_F(TonemapLookGpuTest, GradingMatchesCpuReference)
	{
		TonemapLook look{};
		ColorGradingParams& g{ look.grading };
		g.temperature = 4500.0f;
		g.tint = 10.0f;
		g.lift = Vector4f{ 0.02f, 0.0f, -0.01f, 0.01f };
		g.gamma = Vector4f{ 0.0f, 0.05f, 0.0f, 0.03f };
		g.gain = Vector4f{ 1.1f, 1.0f, 0.9f, 1.05f };
		g.offset = Vector4f{ 0.01f, 0.0f, 0.0f, 0.0f };
		g.contrast = 1.15f;
		g.saturation = 0.85f;
		g.hue = 10.0f;
		const colorgrade::ColorGradeGpuConstants constants{ colorgrade::MakeGpuConstants(g) };
		ASSERT_EQ(constants.enabled, 1u);

		const std::vector<Vector3f> inputs{ Ramps(4) };
		const std::vector<int32_t> graded{ Run(inputs, 4, look) };
		int32_t worst{ 0 };
		int32_t changed{ 0 };
		for (uint32_t i{ 0 }; i < kWidth * 4; ++i)
		{
			const colorgrade::Float3 in{ inputs[i].GetX(), inputs[i].GetY(), inputs[i].GetZ() };
			const colorgrade::Float3 out{ colorgrade::ApplyColorGradeReference(constants, in) };
			const std::array<int32_t, 3> expected{ Expected(Vector3f{ out[0], out[1], out[2] }) };
			const std::array<int32_t, 3> plain{ Expected(inputs[i]) };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				const int32_t d{ std::abs(graded[i * 3 + c] - expected[c]) };
				worst = (std::max)(worst, d);
				changed += expected[c] != plain[c] ? 1 : 0;
				EXPECT_LE(d, 2) << "px " << i << " ch " << c;
			}
		}
		std::printf("[tonemap look] grading vs CPU reference: worst |diff| = %d / 255、グレードで変わった成分 %d\n", worst, changed);
		EXPECT_GT(changed, 300) << "前提: このグレードで大半の画素が変わる(変わらないなら比較が意味を持たない)";
	}

	// ビネット: 一様な灰色で、中心は変わらず、隅は式どおりに暗くなる。
	TEST_F(TonemapLookGpuTest, VignetteDarkensOnlyTheCorners)
	{
		constexpr uint32_t kHeight{ 64 };
		std::vector<Vector3f> inputs(static_cast<size_t>(kWidth) * kHeight, Vector3f{ Quantize(0.18f), Quantize(0.18f), Quantize(0.18f) });
		TonemapLook look{};
		look.vignette.intensity = 0.8f;
		look.vignette.size = 0.3f;
		look.vignette.feather = 0.6f;
		const std::vector<int32_t> result{ Run(inputs, kHeight, look) };
		const std::array<int32_t, 3> plain{ Expected(inputs[0]) };
		const auto at = [&](const uint32_t x, const uint32_t y) { return result[(y * kWidth + x) * 3 + 1]; };
		EXPECT_NEAR(at(32, 32), plain[1], 1) << "中心は変わらない";
		// 隅の画素(0, 0): uv = (0.5/64, 0.5/64)、正方形なので d = |p| × 1。
		const float p{ (0.5f / 64.0f - 0.5f) * 2.0f };
		const float d{ std::sqrt(2.0f * p * p) };
		const float t{ std::clamp((d - 0.3f) / 0.6f, 0.0f, 1.0f) };
		const float factor{ 1.0f - 0.8f * t * t * (3.0f - 2.0f * t) };
		const std::array<int32_t, 3> corner{ Expected(Vector3f{ 0.18f * factor, 0.18f * factor, 0.18f * factor }) };
		EXPECT_NEAR(at(0, 0), corner[1], 2) << "隅は式どおりに暗くなる";
		EXPECT_LT(at(0, 0), plain[1] - 20);
	}

	// 色収差: 右寄りの白い縦線(x = 54..56)で、R の重心は外(右)へ・B の重心は内(左)へずれ、G はそのまま。
	TEST_F(TonemapLookGpuTest, ChromaticAberrationSplitsRedOutwardAndBlueInward)
	{
		constexpr uint32_t kHeight{ 64 };
		std::vector<Vector3f> inputs(static_cast<size_t>(kWidth) * kHeight, Vector3f{ 0.0f, 0.0f, 0.0f });
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 54 }; x <= 56; ++x)
			{
				inputs[y * kWidth + x] = Vector3f{ 1.0f, 1.0f, 1.0f };
			}
		}
		TonemapLook look{};
		look.chromaticAberration.intensity = 0.05f;
		const std::vector<int32_t> result{ Run(inputs, kHeight, look) };
		const uint32_t row{ 32 };
		double centroid[3]{ 0.0, 0.0, 0.0 };
		double weight[3]{ 0.0, 0.0, 0.0 };
		for (uint32_t x{ 40 }; x < kWidth; ++x)
		{
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				const double v{ static_cast<double>(result[(row * kWidth + x) * 3 + c]) };
				centroid[c] += v * x;
				weight[c] += v;
			}
		}
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			ASSERT_GT(weight[c], 0.0);
			centroid[c] /= weight[c];
		}
		std::printf("[tonemap look] 色収差の重心 x: R %.2f / G %.2f / B %.2f\n", centroid[0], centroid[1], centroid[2]);
		EXPECT_NEAR(centroid[1], 55.0, 0.3) << "G はずれない(ずれた R だけ・B だけの画素を ACES が僅かに G へ写す分だけ動く)";
		EXPECT_GT(centroid[0], centroid[1] + 0.5) << "R は外へ";
		EXPECT_LT(centroid[2], centroid[1] - 0.5) << "B は内へ";
	}

	// 色収差(横長の画面 64×16・斜めの位置): R / B のずれは画素の空間で中心からの向きに沿う(uv のまま正規化すると縦横比で向きが曲がる)。
	TEST_F(TonemapLookGpuTest, ChromaticAberrationFollowsTheRadialDirectionOnWideScreens)
	{
		constexpr uint32_t kHeight{ 16 };
		std::vector<Vector3f> inputs(static_cast<size_t>(kWidth) * kHeight, Vector3f{ 0.0f, 0.0f, 0.0f });
		for (uint32_t y{ 11 }; y <= 13; ++y)
		{
			for (uint32_t x{ 51 }; x <= 53; ++x)
			{
				inputs[y * kWidth + x] = Vector3f{ 1.0f, 1.0f, 1.0f };
			}
		}
		TonemapLook look{};
		look.chromaticAberration.intensity = 0.05f;
		const std::vector<int32_t> result{ Run(inputs, kHeight, look) };
		double cx[3]{};
		double cy[3]{};
		double w[3]{};
		for (uint32_t y{ 0 }; y < kHeight; ++y)
		{
			for (uint32_t x{ 40 }; x < kWidth; ++x)
			{
				for (uint32_t c{ 0 }; c < 3; ++c)
				{
					const double v{ static_cast<double>(result[(y * kWidth + x) * 3 + c]) };
					cx[c] += v * (x + 0.5);
					cy[c] += v * (y + 0.5);
					w[c] += v;
				}
			}
		}
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			ASSERT_GT(w[c], 0.0);
			cx[c] /= w[c];
			cy[c] /= w[c];
		}
		// 中心(32, 8)から点(52.5, 12.5)への画素の向き。R − B の重心の差がこの向きに沿うこと(なす角 10° 以内)。
		const double dirX{ 52.5 - 32.0 };
		const double dirY{ 12.5 - 8.0 };
		const double splitX{ cx[0] - cx[2] };
		const double splitY{ cy[0] - cy[2] };
		const double cosine{ (dirX * splitX + dirY * splitY) / (std::sqrt(dirX * dirX + dirY * dirY) * std::sqrt(splitX * splitX + splitY * splitY)) };
		std::printf("[tonemap look] 横長の色収差: R − B = (%.2f, %.2f) / 中心からの向き (%.1f, %.1f) / cos = %.4f\n", splitX, splitY, dirX, dirY, cosine);
		EXPECT_GT(splitX, 0.5) << "R が外へ";
		EXPECT_GT(cosine, std::cos(Math::DegreesToRadians(10.0f))) << "ずれが中心からの向きに沿わない";
	}
}
