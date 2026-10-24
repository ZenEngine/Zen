// HDR 出力(Docs/Design/HdrOutput.md)の検証。
//  - UcsToneMapping: CPU 参照が元実装(gt7_tone_mapping.cpp 1.0 の main)の出力と一致する(移植の正しさ)。
//  - TonemapPass::AddPassHdr: GPU の表示リニア出力が CPU 参照(ACES 2.0 のピーク別パラメータ / UCS)と一致し、ピークを超えない。
//  - DisplayCompositor: viewport の合成・UI の層の合成・scRGB / HDR10(PQ)の符号化・撮影用の SDR 化が式どおり。
//  - RenderPipeline: HDR 表示の view で Tonemap が HdrOutputColor を書き、FinalColor が透明な層になる(宣言違反 0)。
//    SDR 表示・置き換え表示(DebugView)では HdrOutputColor が無い。
#include "Post/Aces2OutputTransform.h"
#include "Post/TonemapPass.h"
#include "Post/UcsToneMapping.h"
#include <ZnRenderer/DisplayCompositor.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/SkyAtmosphereFeature.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/GpuUploadManager.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gViewParamsCB(PerView 定数のミラー)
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
		// ---- CPU 側の式(シェーダ Core.Color / DisplayComposite.slang と同じ定義)。 ----
		float SrgbToLinear(const float c)
		{
			return c <= 0.04045f ? c / 12.92f : std::pow((c + 0.055f) / 1.055f, 2.4f);
		}
		float LinearToSrgb(float c)
		{
			c = std::clamp(c, 0.0f, 1.0f);
			return c <= 0.0031308f ? c * 12.92f : 1.055f * std::pow(c, 1.0f / 2.4f) - 0.055f;
		}
		Vector3f Rec709ToRec2020(const Vector3f& c)
		{
			return Vector3f{
				0.627403896f * c.GetX() + 0.329283039f * c.GetY() + 0.0433130657f * c.GetZ(),
				0.0690972894f * c.GetX() + 0.919540395f * c.GetY() + 0.0113623156f * c.GetZ(),
				0.0163914389f * c.GetX() + 0.0880133079f * c.GetY() + 0.895595253f * c.GetZ() };
		}
		Vector3f Rec2020ToRec709(const Vector3f& c)
		{
			return Vector3f{
				1.66049100f * c.GetX() - 0.58764114f * c.GetY() - 0.07284986f * c.GetZ(),
				-0.12455047f * c.GetX() + 1.13289990f * c.GetY() - 0.00834942f * c.GetZ(),
				-0.01815076f * c.GetX() - 0.10057890f * c.GetY() + 1.11872966f * c.GetZ() };
		}
		float NitsToPq(const float nits)
		{
			const float m1{ 0.1593017578125f };
			const float m2{ 78.84375f };
			const float c1{ 0.8359375f };
			const float c2{ 18.8515625f };
			const float c3{ 18.6875f };
			const float y{ std::clamp(nits / 10000.0f, 0.0f, 1.0f) };
			const float ym{ std::pow(y, m1) };
			return std::pow((c1 + c2 * ym) / (1.0f + c3 * ym), m2);
		}

		// IEEE half ⇄ float(入力は half に丸めてから CPU 参照へ渡す)。
		uint16_t FloatToHalf(const float value)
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
		float HalfToFloat(const uint16_t h)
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
		float RoundToHalf(const float v) { return HalfToFloat(FloatToHalf(v)); }

		// 相対 + 絶対の許容。
		bool Near(const float actual, const float expected, const float relative, const float absolute)
		{
			return std::abs(actual - expected) <= (std::max)(absolute, relative * std::abs(expected));
		}

		struct Rgba8 final { uint8_t r, g, b, a; };

		class HdrOutputGpuTest : public ::testing::Test
		{
		protected:
			static constexpr uint32_t kWidth{ 64 }; // FP16 = 512B / 8bit = 256B = 行ピッチ整列(パディング無しで読める)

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

			// 1 行のテクスチャを作って中身を上げる(SrvPixel で待つ)。bytes = kWidth × 画素サイズ。
			rhi::TextureHandle UploadRow(const rhi::TextureFormat format, const void* bytes, const uint32_t bytesPerPixel, const char8_t* name)
			{
				rhi::TextureCreateDesc desc{};
				desc.width = kWidth;
				desc.height = 1;
				desc.format = format;
				desc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				desc.debugName = name;
				const rhi::TextureHandle texture{ _device->CreateTexture(desc) };
				const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(texture, 0) };
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HdrTestStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), bytes, static_cast<size_t>(kWidth) * bytesPerPixel);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::Undefined, .after = rhi::PipelineAccess::CopyDst });
				context->CopyBufferToTexture(texture, 0, 0, staging, 0);
				context->TextureLayoutBarrier({ .texture = texture, .before = rhi::PipelineAccess::CopyDst, .after = rhi::PipelineAccess::SrvPixel });
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return texture;
			}

			rhi::TextureHandle UploadHalfRow(const std::vector<Vector3f>& values, const char8_t* name)
			{
				std::vector<uint16_t> texels(static_cast<size_t>(kWidth) * 4);
				for (uint32_t x{ 0 }; x < kWidth; ++x)
				{
					texels[x * 4 + 0] = FloatToHalf(values[x].GetX());
					texels[x * 4 + 1] = FloatToHalf(values[x].GetY());
					texels[x * 4 + 2] = FloatToHalf(values[x].GetZ());
					texels[x * 4 + 3] = FloatToHalf(1.0f);
				}
				return UploadRow(rhi::TextureFormat::R16G16B16A16_Float, texels.data(), 8, name);
			}

			rhi::TextureHandle UploadBgra8Row(const std::vector<Rgba8>& values, const char8_t* name)
			{
				std::vector<uint8_t> texels(static_cast<size_t>(kWidth) * 4);
				for (uint32_t x{ 0 }; x < kWidth; ++x)
				{
					texels[x * 4 + 0] = values[x].b;
					texels[x * 4 + 1] = values[x].g;
					texels[x * 4 + 2] = values[x].r;
					texels[x * 4 + 3] = values[x].a;
				}
				return UploadRow(rhi::TextureFormat::B8G8R8A8_Unorm, texels.data(), 4, name);
			}

			// グラフを 1 回組んで実行し、build が返したテクスチャ(kWidth × 1)を読み戻す。
			template<class BuildFn>
			std::vector<uint8_t> RunAndReadback(const uint32_t bytesPerPixel, BuildFn&& build)
			{
				const uint32_t rowBytes{ kWidth * bytesPerPixel };
				const uint32_t rowPitch{ (rowBytes + 255u) & ~255u };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = rowPitch,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HdrTestReadback" }) };
				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle result{ build(graph) };
					struct ReadbackData { RGTextureSRV source{}; };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HdrTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = rowPitch, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					graph.AddComputePass<ReadbackData>(u8"HdrTestReadbackCopy",
						[&](ComputePassBuilder& builder, ReadbackData& data)
						{
							data.source = builder.Read(graph.CreateSRV(result), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, result](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(result), 0, 0);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();
				std::vector<uint8_t> bytes(rowBytes);
				std::memcpy(bytes.data(), _device->GetMappedAddress(readback), rowBytes);
				_device->DestroyBuffer(readback);
				return bytes;
			}

			static Vector3f ReadHalf(const std::vector<uint8_t>& bytes, const uint32_t x)
			{
				uint16_t texel[4]{};
				std::memcpy(texel, bytes.data() + static_cast<size_t>(x) * 8, 8);
				return Vector3f{ HalfToFloat(texel[0]), HalfToFloat(texel[1]), HalfToFloat(texel[2]) };
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};
	}

	// ---- UCS トーンマップの CPU 参照 = 元実装の出力(gt7_tone_mapping.cpp 1.0 の main を /fp:strict でビルドして得た値)。 ----
	TEST(UcsToneMapping, MatchesOriginalSampleOutputs)
	{
		const Vector3f inputs[3]{ { 0.5f, 1.23f, 0.75f }, { 12.3f, 34.3f, 56.9f }, { 1504.7f, 64.51f, 0.5f } };
		const char* const labels[4]{ "SDR", "HDR 1000", "HDR 4000", "HDR 10000" };
		const ucstonemap::Params params[4]{
			ucstonemap::MakeSdrParams(), ucstonemap::MakeHdrParams(1000.0f), ucstonemap::MakeHdrParams(4000.0f), ucstonemap::MakeHdrParams(10000.0f) };
		const float expected[4][3][3]{
			{ { 0.199622497f, 0.490702957f, 0.299567759f }, { 1.0f, 1.0f, 1.0f }, { 1.0f, 1.0f, 0.738751173f } },
			{ { 0.499823183f, 1.23000073f, 0.749995232f }, { 10.0f, 10.0f, 10.0f }, { 10.0f, 10.0f, 6.70674753f } },
			{ { 0.499823183f, 1.23000073f, 0.749995232f }, { 11.3541918f, 30.0719719f, 40.0f }, { 40.0f, 40.0f, 23.8477116f } },
			{ { 0.499823183f, 1.23000073f, 0.749995232f }, { 12.2778416f, 34.240509f, 56.3958817f }, { 91.7267075f, 68.0243073f, 42.5751343f } },
		};
		for (uint32_t c{ 0 }; c < 4; ++c)
		{
			for (uint32_t i{ 0 }; i < 3; ++i)
			{
				const Vector3f actual{ ucstonemap::Apply(params[c], inputs[i]) };
				const float a[3]{ actual.GetX(), actual.GetY(), actual.GetZ() };
				for (uint32_t ch{ 0 }; ch < 3; ++ch)
				{
					EXPECT_TRUE(Near(a[ch], expected[c][i][ch], 1e-4f, 1e-5f)) << labels[c] << " input " << i << " ch" << ch
						<< ": expected " << expected[c][i][ch] << " actual " << a[ch];
				}
			}
		}
	}

	// SDR と HDR で中間調の絶対輝度が揃い(SDR の 1.0 = 紙白 250 nits と仮定)、HDR はピークを超えず単調。
	TEST(UcsToneMapping, MidtonesMatchAcrossOutputsAndRespectPeak)
	{
		const ucstonemap::Params sdr{ ucstonemap::MakeSdrParams() };
		const ucstonemap::Params hdr{ ucstonemap::MakeHdrParams(1000.0f) };
		const Vector3f gray{ 0.18f, 0.18f, 0.18f };
		const float sdrNits{ ucstonemap::Apply(sdr, gray).GetY() * ucstonemap::kSdrPaperWhiteNits };
		const float hdrNits{ ucstonemap::Apply(hdr, gray).GetY() * 100.0f };
		EXPECT_NEAR(sdrNits, hdrNits, hdrNits * 0.02f) << "中間調(0.18)の輝度が SDR と HDR で揃っていない";

		float previous{ -1.0f };
		for (uint32_t i{ 0 }; i <= 200; ++i)
		{
			const float x{ std::pow(10.0f, -3.0f + 6.0f * static_cast<float>(i) / 200.0f) }; // 0.001 .. 1000
			const float y{ ucstonemap::Apply(hdr, Vector3f{ x, x, x }).GetY() };
			EXPECT_GE(y, previous) << "単調でない: x=" << x;
			EXPECT_LE(y, hdr.peak + 1e-5f) << "ピーク超え: x=" << x;
			previous = y;
		}
	}

	// ACES 2.0 のピーク別パラメータ: 出力の単位は 1.0 = 100 nits(ピークではない)で、明るい入力はピークへ近づくが超えない。
	TEST(Aces2OutputTransformHdr, OutputIsHundredNitsUnitAndBoundedByPeak)
	{
		auto params{ std::make_unique<aces2::Params>() };
		aces2::BuildParams(*params, 1000.0f);
		const float bright{ aces2::Apply(*params, Vector3f{ 1000.0f, 1000.0f, 1000.0f }).GetY() };
		EXPECT_GT(bright, 9.0f) << "1000 nits ピークで明るい白が 900 nits に届かない(単位が 1.0 = ピークになっている?)";
		// ガマット圧縮後の残差でピークをわずかに超える(実測 1000 nits → 10.06)。SDR でも同じ理由で saturate しており、
		// GPU 経路(PsTonemapHdr)は [0, peak] へ収める(TonemapHdrMatchesCpuReference が確認)。ここは単位の取り違え
		// (1.0 = ピークなら 0.1 付近、1.0 = 10000 nits なら桁違い)を落とすための上限。
		EXPECT_LE(bright, 10.0f * 1.01f) << "ピーク(10.0 = 1000 nits)を 1% 以上超えた";
		const float gray{ aces2::Apply(*params, Vector3f{ 0.18f, 0.18f, 0.18f }).GetY() };
		EXPECT_GT(gray, 0.05f);
		EXPECT_LT(gray, 0.3f) << "中間調が 30 nits を超えた(HDR でも中間調は SDR 付近に留まるはず)";
	}

	// 表示リニア(RGBA16F)出力が CPU 参照と一致する(ACES = ピーク別パラメータ、UCS = Rec.2020 で処理して Rec.709 へ)。
	TEST_F(HdrOutputGpuTest, TonemapHdrMatchesCpuReference)
	{
		std::vector<Vector3f> inputs(kWidth);
		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			const float t{ static_cast<float>(x) / static_cast<float>(kWidth - 1) };
			const Vector3f v{ x % 3 == 0 ? Vector3f{ t * t * 60.0f, t * t * 60.0f, t * t * 60.0f }     // 無彩色 0..60
				: x % 3 == 1 ? Vector3f{ 20.0f * t, 0.4f * t, 0.1f }                                     // 明るい赤
				: Vector3f{ 0.05f + 0.2f * t, 0.3f + 2.0f * t, 4.0f * (1.0f - t) } };                   // 緑⇄青
			inputs[x] = Vector3f{ RoundToHalf(v.GetX()), RoundToHalf(v.GetY()), RoundToHalf(v.GetZ()) };
		}
		const rhi::TextureHandle hdr{ UploadHalfRow(inputs, u8"HdrTestScene") };
		constexpr float kPeakNits{ 1000.0f };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		for (const int32_t tonemapOperator : { 2, 3 })
		{
			(void)console.Execute(tonemapOperator == 2 ? u8"r.Tonemap 2" : u8"r.Tonemap 3");
			TonemapPass tonemap{ *_device, *_shaders, *_psoCache };
			const std::vector<uint8_t> bytes{ RunAndReadback(8, [&](RenderGraph& graph)
			{
				const RGTextureHandle rgHdr{ graph.ImportTexture(u8"HdrTestScene", hdr, _device->GetTextureDesc(hdr),
					rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				return tonemap.AddPassHdr(graph, rgHdr, kWidth, 1, RGBufferHandle{}, 1.0f, 0.0f, kPeakNits);
			}) };

			auto acesParams{ std::make_unique<aces2::Params>() };
			aces2::BuildParams(*acesParams, kPeakNits);
			const ucstonemap::Params ucsParams{ ucstonemap::MakeHdrParams(kPeakNits) };
			float worst{ 0.0f };
			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				Vector3f expected{};
				if (tonemapOperator == 2)
				{
					const Vector3f raw{ aces2::Apply(*acesParams, inputs[x]) };
					expected = Vector3f{ std::clamp(raw.GetX(), 0.0f, 10.0f), std::clamp(raw.GetY(), 0.0f, 10.0f), std::clamp(raw.GetZ(), 0.0f, 10.0f) };
				}
				else
				{
					expected = Rec2020ToRec709(ucstonemap::Apply(ucsParams, Rec709ToRec2020(inputs[x])));
				}
				const Vector3f actual{ ReadHalf(bytes, x) };
				const float a[3]{ actual.GetX(), actual.GetY(), actual.GetZ() };
				const float e[3]{ expected.GetX(), expected.GetY(), expected.GetZ() };
				for (uint32_t ch{ 0 }; ch < 3; ++ch)
				{
					worst = (std::max)(worst, std::abs(a[ch] - e[ch]));
					EXPECT_TRUE(Near(a[ch], e[ch], 0.01f, 0.004f)) << "r.Tonemap " << tonemapOperator << " px" << x << " ch" << ch
						<< " in=(" << inputs[x].GetX() << "," << inputs[x].GetY() << "," << inputs[x].GetZ() << ") expected=" << e[ch] << " actual=" << a[ch];
					if (tonemapOperator == 2)
					{
						EXPECT_LE(a[ch], 10.0f + 0.01f) << "ピーク(1000 nits = 10.0)を超えた: px" << x;
					}
				}
			}
			std::printf("[TonemapHdr] r.Tonemap %d vs CPU reference: worst |diff| = %.5f\n", tonemapOperator, worst);
		}
		(void)console.Execute(u8"r.Tonemap 2");
		_device->DestroyTexture(hdr);
	}

	// 窓の合成先 + UI の層 → scRGB(1.0 = 80 nits)/ HDR10(Rec.2020 + PQ)の符号化。UI は紙白の明るさで premultiplied α 合成。
	TEST_F(HdrOutputGpuTest, EncodeMatchesScRgbAndPq)
	{
		constexpr float kPaperWhiteNits{ 240.0f };
		const float paperWhiteScale{ kPaperWhiteNits / 100.0f };
		std::vector<Vector3f> scene(kWidth);
		std::vector<Rgba8> ui(kWidth);
		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			const float t{ static_cast<float>(x) / static_cast<float>(kWidth - 1) };
			scene[x] = Vector3f{ RoundToHalf(12.0f * t * t), RoundToHalf(3.0f * t), RoundToHalf(0.25f + 0.5f * t) };
			// UI: 前半は透明、後半は不透明 / 半透明(premultiplied)が交互。
			if (x < kWidth / 2) { ui[x] = Rgba8{ 0, 0, 0, 0 }; }
			else if (x % 2 == 0) { ui[x] = Rgba8{ 200, 100, 50, 255 }; }
			else { ui[x] = Rgba8{ 64, 32, 96, 128 }; } // 不透明時の色 ≒ (128, 64, 191) を α 0.5 で premultiply
		}
		const rhi::TextureHandle sceneTexture{ UploadHalfRow(scene, u8"HdrTestCompose") };
		const rhi::TextureHandle uiTexture{ UploadBgra8Row(ui, u8"HdrTestUi") };
		DisplayCompositor compositor{ *_device, *_shaders, *_psoCache };

		const auto expectedLinear = [&](const uint32_t x)
		{
			const float a{ static_cast<float>(ui[x].a) / 255.0f };
			const float premul[3]{ ui[x].r / 255.0f, ui[x].g / 255.0f, ui[x].b / 255.0f };
			const float base[3]{ scene[x].GetX(), scene[x].GetY(), scene[x].GetZ() };
			float out[3]{};
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				const float straight{ a > 0.0f ? std::clamp(premul[c] / a, 0.0f, 1.0f) : 0.0f };
				out[c] = SrgbToLinear(straight) * paperWhiteScale * a + base[c] * (1.0f - a);
			}
			return Vector3f{ out[0], out[1], out[2] };
		};

		for (const DisplayOutputMode mode : { DisplayOutputMode::HdrScRgb, DisplayOutputMode::Hdr10 })
		{
			const bool hdr10{ mode == DisplayOutputMode::Hdr10 };
			const rhi::TextureFormat format{ hdr10 ? rhi::TextureFormat::R10G10B10A2_Unorm : rhi::TextureFormat::R16G16B16A16_Float };
			const std::vector<uint8_t> bytes{ RunAndReadback(hdr10 ? 4u : 8u, [&](RenderGraph& graph)
			{
				const RGTextureHandle compose{ graph.ImportTexture(u8"HdrTestCompose", sceneTexture, _device->GetTextureDesc(sceneTexture),
					rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				const RGTextureHandle uiLayer{ graph.ImportTexture(u8"HdrTestUi", uiTexture, _device->GetTextureDesc(uiTexture),
					rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
				rhi::TextureDesc backDesc{};
				backDesc.width = kWidth;
				backDesc.height = 1;
				backDesc.format = format;
				backDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
				const RGTextureHandle backBuffer{ graph.CreateTexture(u8"HdrTestBackBuffer", backDesc) };
				return compositor.AddEncode(graph, compose, uiLayer, backBuffer, mode, kPaperWhiteNits);
			}) };

			for (uint32_t x{ 0 }; x < kWidth; ++x)
			{
				const Vector3f lin{ expectedLinear(x) };
				if (hdr10)
				{
					uint32_t packed{}; std::memcpy(&packed, bytes.data() + static_cast<size_t>(x) * 4, 4);
					const float actual[3]{ (packed & 0x3FFu) / 1023.0f, ((packed >> 10) & 0x3FFu) / 1023.0f, ((packed >> 20) & 0x3FFu) / 1023.0f };
					const Vector3f rec2020{ Rec709ToRec2020(lin) };
					const float expected[3]{
						NitsToPq((std::max)(rec2020.GetX(), 0.0f) * 100.0f),
						NitsToPq((std::max)(rec2020.GetY(), 0.0f) * 100.0f),
						NitsToPq((std::max)(rec2020.GetZ(), 0.0f) * 100.0f) };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						EXPECT_NEAR(actual[c], expected[c], 1.6f / 1023.0f) << "HDR10 px" << x << " ch" << c;
					}
				}
				else
				{
					const Vector3f actual{ ReadHalf(bytes, x) };
					const float a[3]{ actual.GetX(), actual.GetY(), actual.GetZ() };
					const float e[3]{ lin.GetX() * 1.25f, lin.GetY() * 1.25f, lin.GetZ() * 1.25f };
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						EXPECT_TRUE(Near(a[c], e[c], 0.004f, 0.002f)) << "scRGB px" << x << " ch" << c << " expected=" << e[c] << " actual=" << a[c];
					}
				}
			}
		}
		_device->DestroyTexture(sceneTexture);
		_device->DestroyTexture(uiTexture);
	}

	// 撮影用の SDR 化: HDR は紙白を 1.0 にして飽和 → sRGB、上の層は sRGB のまま premultiplied で重ねる。
	TEST_F(HdrOutputGpuTest, SdrResolveSaturatesAtPaperWhiteAndOverlaysInSrgb)
	{
		constexpr float kPaperWhiteNits{ 200.0f };
		std::vector<Vector3f> scene(kWidth);
		std::vector<Rgba8> overlay(kWidth);
		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			const float t{ static_cast<float>(x) / static_cast<float>(kWidth - 1) };
			scene[x] = Vector3f{ RoundToHalf(4.0f * t), RoundToHalf(1.0f * t), RoundToHalf(0.1f) }; // 紙白(2.0)を超える所を含む
			overlay[x] = x % 4 == 0 ? Rgba8{ 255, 255, 255, 255 } : x % 4 == 1 ? Rgba8{ 40, 80, 0, 128 } : Rgba8{ 0, 0, 0, 0 };
		}
		const rhi::TextureHandle sceneTexture{ UploadHalfRow(scene, u8"HdrTestResolveScene") };
		const rhi::TextureHandle overlayTexture{ UploadBgra8Row(overlay, u8"HdrTestResolveOverlay") };
		DisplayCompositor compositor{ *_device, *_shaders, *_psoCache };

		const std::vector<uint8_t> bytes{ RunAndReadback(4, [&](RenderGraph& graph)
		{
			const RGTextureHandle hdrColor{ graph.ImportTexture(u8"HdrTestResolveScene", sceneTexture, _device->GetTextureDesc(sceneTexture),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle sdrColor{ graph.ImportTexture(u8"HdrTestResolveOverlay", overlayTexture, _device->GetTextureDesc(overlayTexture),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			return compositor.AddSdrResolve(graph, hdrColor, sdrColor, kWidth, 1, kPaperWhiteNits);
		}) };

		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			const float a{ overlay[x].a / 255.0f };
			const float base[3]{ scene[x].GetX(), scene[x].GetY(), scene[x].GetZ() };
			const float over[3]{ overlay[x].r / 255.0f, overlay[x].g / 255.0f, overlay[x].b / 255.0f };
			const uint8_t* texel{ bytes.data() + static_cast<size_t>(x) * 4 }; // BGRA
			const int32_t actual[3]{ texel[2], texel[1], texel[0] };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				const float srgb{ LinearToSrgb(base[c] / (kPaperWhiteNits / 100.0f)) };
				const int32_t expected{ static_cast<int32_t>(std::lround(std::clamp(over[c] + srgb * (1.0f - a), 0.0f, 1.0f) * 255.0f)) };
				EXPECT_LE(std::abs(actual[c] - expected), 1) << "px" << x << " ch" << c << " expected=" << expected << " actual=" << actual[c];
			}
		}
		_device->DestroyTexture(sceneTexture);
		_device->DestroyTexture(overlayTexture);
	}

	// viewport の合成: HDR が無い viewport(置き換え表示)は SDR 画像を不透明として紙白で載せ、矩形の外は背景色(紙白)のまま。
	TEST_F(HdrOutputGpuTest, ViewportCompositeWritesOnlyTheRectangle)
	{
		constexpr float kPaperWhiteNits{ 300.0f };
		constexpr int32_t kRectX{ 16 };
		constexpr uint32_t kRectWidth{ 32 };
		std::vector<Rgba8> image(kWidth);
		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			image[x] = Rgba8{ static_cast<uint8_t>(x * 4), 128, static_cast<uint8_t>(255 - x * 4), 7 }; // α は無視される(不透明扱い)
		}
		// viewport の出力は矩形と同寸(32px)。上げる行は 64px なので先頭 32px を使う。
		const rhi::TextureHandle imageTexture{ UploadBgra8Row(image, u8"HdrTestViewportImage") };
		DisplayCompositor compositor{ *_device, *_shaders, *_psoCache };
		const LinearColor clearSrgb{ 0.39f, 0.58f, 0.93f, 1.0f };

		const std::vector<uint8_t> bytes{ RunAndReadback(8, [&](RenderGraph& graph)
		{
			const RGTextureHandle sdrColor{ graph.ImportTexture(u8"HdrTestViewportImage", imageTexture, _device->GetTextureDesc(imageTexture),
				rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
			const RGTextureHandle compose{ DisplayCompositor::AddComposeTarget(graph, kWidth, 1, clearSrgb, kPaperWhiteNits) };
			return compositor.AddViewportComposite(graph, compose, RGTextureHandle{}, sdrColor, kRectX, 0, kRectWidth, 1, kPaperWhiteNits);
		}) };

		const float scale{ kPaperWhiteNits / 100.0f };
		for (uint32_t x{ 0 }; x < kWidth; ++x)
		{
			const bool inside{ static_cast<int32_t>(x) >= kRectX && x < kRectX + kRectWidth };
			const uint32_t local{ x - static_cast<uint32_t>(kRectX) };
			const float expected[3]{
				inside ? SrgbToLinear(image[local].r / 255.0f) * scale : SrgbToLinear(clearSrgb.GetR()) * scale,
				inside ? SrgbToLinear(image[local].g / 255.0f) * scale : SrgbToLinear(clearSrgb.GetG()) * scale,
				inside ? SrgbToLinear(image[local].b / 255.0f) * scale : SrgbToLinear(clearSrgb.GetB()) * scale };
			const Vector3f actual{ ReadHalf(bytes, x) };
			const float a[3]{ actual.GetX(), actual.GetY(), actual.GetZ() };
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				EXPECT_TRUE(Near(a[c], expected[c], 0.004f, 0.002f)) << "px" << x << (inside ? "(矩形内)" : "(矩形外)") << " ch" << c
					<< " expected=" << expected[c] << " actual=" << a[c];
			}
		}
		_device->DestroyTexture(imageTexture);
	}

	// パイプラインの分岐: HDR 表示の Lit は HdrOutputColor(RGBA16F)を出し、FinalColor は透明な層(α = 0)になる。
	// SDR 表示と DebugView 分岐は HdrOutputColor を出さない。どの組でも宣言違反 0。FXAA(HDR 側へ掛かる)も通す。
	TEST(HdrOutputPipeline, HdrDisplayProducesHdrColorAndTransparentOverlayLayer)
	{
		std::unique_ptr<rhi::Device> device{ rhi::CreateDevice(rhi::DeviceDesc{
			.validationLevel = rhi::ValidationLevel::Disabled, .rootSignature = zen::MakeGlobalRootSignatureDesc() }) };
		if (!device)
		{
			GTEST_SKIP() << "RHI デバイスを生成できません。";
		}
		RenderSystem system{ std::move(device) };
		RenderScene scene{ system };
		RenderGraphResourcePool pool{ system.GetDevice() };
		TaskSystem taskSystem{ TaskSystemDesc{ .debugName = u8"HdrOutputPipelineTest" } };

		ConsoleRegistry& console{ ConsoleRegistry::Get() };
		(void)console.Execute(u8"r.XeSS 0");
		(void)console.Execute(u8"r.VolumetricClouds 0");
		(void)console.Execute(u8"r.SSR 0");
		(void)console.Execute(u8"r.AA 2"); // FXAA を HDR 側へ掛ける経路を通す

		GpuDirectionalLight sun{};
		sun.intensity = 4.0f;
		sun.color[0] = sun.color[1] = sun.color[2] = 1.0f;
		sun.direction[0] = 0.3f;
		sun.direction[1] = -0.8f;
		sun.direction[2] = 0.5f;
		(void)scene.GetDirectionalLightFeature().AcquireLight(sun, false);
		// 空(大気)を出す = 画面に 0 でない画素がある(ジオメトリ無し・ライトだけだと SDR も HDR も真っ黒で、値の検査が成り立たない)。
		scene.GetSkyAtmosphereFeature().SetParameters(SkyAtmosphereParams{});

		constexpr uint32_t kWidth{ 64 };
		constexpr uint32_t kHeight{ 32 };
		constexpr uint64_t kViewportId{ 23 };
		struct FrameCase final
		{
			ViewMode viewMode;
			DisplayOutputMode display;
			bool expectHdr;
		};
		const FrameCase cases[]{
			{ ViewMode::Lit, DisplayOutputMode::HdrScRgb, true },
			{ ViewMode::Lit, DisplayOutputMode::Hdr10, true },
			{ ViewMode::Lit, DisplayOutputMode::Sdr, false },
			{ ViewMode::Depth, DisplayOutputMode::HdrScRgb, false }, // 置き換え表示 = 不透明の SDR 画像(表示側が紙白で載せる)
		};

		uint32_t frameIndex{ 0 };
		for (const FrameCase& frameCase : cases)
		{
			system.GetDevice().BeginFrame();
			system.GetUploads().RetireCompleted();
			system.GetUploads().Flush();
			const rhi::BufferHandle readback{ system.GetDevice().CreateBuffer({ .sizeInBytes = static_cast<uint64_t>(kWidth) * 4 * kHeight,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HdrPipelineReadback" }) };
			// HDR 出力(RGBA16F・64px × 8B = 512B = 行ピッチ整列)。読み手が無いと HDR のトーンマップと FXAA はカリングされる
			// = 走らない。読み戻して値を検査することで、HDR 側の経路を実際に実行させる。
			const rhi::BufferHandle hdrReadback{ system.GetDevice().CreateBuffer({ .sizeInBytes = static_cast<uint64_t>(kWidth) * 8 * kHeight,
				.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HdrPipelineHdrReadback" }) };
			rhi::TextureFormat hdrFormat{ rhi::TextureFormat::Undefined };
			{
				RenderGraph graph{ system.GetDevice(), pool, nullptr, &taskSystem };
				RenderPipeline& pipeline{ system.GetOrCreateViewportPipeline(kViewportId) };

				const Matrix44f cameraToWorld{ Matrix44f::FromScaleRotationTranslation(
					Vector3f{ 1.0f, 1.0f, 1.0f }, Quaternion::FromRotationY(Math::Pi), Vector3f{ 0.0f, 2.0f, -2.0f }) };
				const Matrix44f viewToClip{ Matrix44f::PerspectiveInfiniteReverseRh(
					Math::Pi / 3.0f, static_cast<float>(kWidth) / static_cast<float>(kHeight), 0.1f) };
				RenderView view{};
				view.SetDimensions(kWidth, kHeight);
				view.SetOutputDimensions(kWidth, kHeight);
				view.SetViewTransforms(cameraToWorld.InverseFast(), viewToClip);
				view.SetUnjitteredViewProj(view.ViewProj());
				view.SetViewId(kViewportId);
				view.SetNearPlane(0.1f);
				RenderViewSettings viewSettings{};
				viewSettings.showGrid = false;
				viewSettings.showViewAxes = false;
				viewSettings.viewMode = frameCase.viewMode;
				view.SetSettings(viewSettings);
				DisplayOutput display{};
				display.mode = frameCase.display;
				display.peakNits = 1000.0f;
				display.paperWhiteNits = 200.0f;
				view.SetDisplayOutput(display);
				view.SetFrameIndex(frameIndex);

				using PerViewConstants = generated::targets::windows_dx12::gViewParamsCB;
				PerViewConstants perView{};
				perView.viewProj = view.ViewProj();
				perView.invViewProj = view.ViewProj().InverseFast();
				perView.cameraWorldPos = Vector3f{ 0.0f, 2.0f, -2.0f };
				perView.prevViewProj = perView.viewProj;
				perView.prevInvViewProj = perView.invViewProj;
				perView.invViewProjUnjittered = perView.invViewProj;
				perView.frameIndex = frameIndex;
				const rhi::TransientAllocation viewConstants{ system.GetDevice().AllocateTransient(sizeof(PerViewConstants), 256) };
				std::memcpy(viewConstants.cpuAddress, &perView, sizeof(PerViewConstants));
				view.SetViewConstants(viewConstants.gpuAddress);
				view.SetViewConstantsUnjittered(viewConstants.gpuAddress);

				const uint32_t violationsBefore{ pipeline.DeclarationViolations() };
				RGTextureHandle hdrColor{};
				const RGTextureHandle color{ pipeline.Render(graph, &scene, view, system.GetOrCreateViewState(kViewportId), &hdrColor) };
				EXPECT_TRUE(color.IsValid()) << "frame " << frameIndex;
				EXPECT_EQ(hdrColor.IsValid(), frameCase.expectHdr) << "frame " << frameIndex;
				EXPECT_EQ(pipeline.DeclarationViolations() - violationsBefore, 0u) << "frame " << frameIndex << ": 宣言違反(ログ参照)";
				EXPECT_FALSE(pipeline.HasValidationErrors());
				if (hdrColor.IsValid())
				{
					hdrFormat = graph.GetTextureDesc(hdrColor).format;
				}

				struct ReadbackData { RGTextureSRV color{}; };
				const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HdrPipelineReadback", readback,
					rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kWidth) * 4 * kHeight, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
					rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
				graph.AddComputePass<ReadbackData>(u8"HdrPipelineReadbackCopy",
					[&](ComputePassBuilder& builder, ReadbackData& data)
					{
						data.color = builder.Read(graph.CreateSRV(color), rhi::PipelineAccess::CopySrc);
						(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
					},
					[readback, color](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
					{
						ctx.CopyTextureToBuffer(readback, 0, registry.GetTexture(color), 0, 0);
					});
				if (hdrColor.IsValid())
				{
					const RGBufferHandle hdrReadbackHandle{ graph.ImportBuffer(u8"HdrPipelineHdrReadback", hdrReadback,
						rhi::BufferDesc{ .sizeInBytes = static_cast<uint64_t>(kWidth) * 8 * kHeight, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					graph.AddComputePass<ReadbackData>(u8"HdrPipelineHdrReadbackCopy",
						[&](ComputePassBuilder& builder, ReadbackData& data)
						{
							data.color = builder.Read(graph.CreateSRV(hdrColor), rhi::PipelineAccess::CopySrc);
							(void)builder.Write(hdrReadbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[hdrReadback, hdrColor](const RenderGraphRegistry& registry, const ReadbackData&, rhi::CommandContext& ctx)
						{
							ctx.CopyTextureToBuffer(hdrReadback, 0, registry.GetTexture(hdrColor), 0, 0);
						});
				}
				graph.Compile();
				system.GetDevice().WaitCpu(graph.Execute());
			}
			system.GetDevice().EndFrame();
			system.GetDevice().WaitIdle();

			if (frameCase.expectHdr)
			{
				EXPECT_EQ(hdrFormat, rhi::TextureFormat::R16G16B16A16_Float) << "frame " << frameIndex;
			}
			// FinalColor の α: HDR 表示の Lit = 透明な層(オーバーレイ無し = 全面 0)/ それ以外 = 不透明(255)。
			const uint8_t* mapped{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(readback)) };
			const uint8_t expectedAlpha{ frameCase.expectHdr ? uint8_t{ 0 } : uint8_t{ 255 } };
			uint32_t mismatches{ 0 };
			uint32_t brightestSdr{ 0 };
			for (uint32_t i{ 0 }; i < kWidth * kHeight; ++i)
			{
				mismatches += mapped[i * 4 + 3] != expectedAlpha ? 1u : 0u;
				brightestSdr = (std::max)(brightestSdr, static_cast<uint32_t>((std::max)({ mapped[i * 4 + 0], mapped[i * 4 + 1], mapped[i * 4 + 2] })));
			}
			std::printf("[HdrPipeline] frame %u: FinalColor の最大コード値 = %u\n", frameIndex, brightestSdr);
			if (!frameCase.expectHdr && frameCase.viewMode == ViewMode::Lit)
			{
				EXPECT_GT(brightestSdr, 0u) << "frame " << frameIndex << ": SDR の Lit が真っ黒(テストの前提 = 空が写る が崩れている)";
			}
			EXPECT_EQ(mismatches, 0u) << "frame " << frameIndex << ": FinalColor の α が " << static_cast<uint32_t>(expectedAlpha) << " でない画素";
			if (frameCase.expectHdr)
			{
				// HDR 出力: 全画素が有限・非負(ACES は [0, peak] に収める)・ピーク(1000 nits = 10.0)以下で、空が写っている(0 ではない)。
				const uint8_t* hdrMapped{ static_cast<const uint8_t*>(system.GetDevice().GetMappedAddress(hdrReadback)) };
				uint32_t invalid{ 0 };
				float brightest{ 0.0f };
				for (uint32_t i{ 0 }; i < kWidth * kHeight; ++i)
				{
					uint16_t texel[4]{};
					std::memcpy(texel, hdrMapped + static_cast<size_t>(i) * 8, 8);
					for (uint32_t c{ 0 }; c < 3; ++c)
					{
						const float v{ HalfToFloat(texel[c]) };
						invalid += (!std::isfinite(v) || v < 0.0f || v > 10.0f + 0.01f) ? 1u : 0u;
						brightest = (std::max)(brightest, v);
					}
				}
				EXPECT_EQ(invalid, 0u) << "frame " << frameIndex << ": HDR 出力に非有限・負・ピーク超えの値";
				EXPECT_GT(brightest, 0.0f) << "frame " << frameIndex << ": HDR 出力が全面 0(トーンマップが走っていない?)";
			}
			system.GetDevice().DestroyBuffer(readback);
			system.GetDevice().DestroyBuffer(hdrReadback);
			++frameIndex;
		}
		(void)console.Execute(u8"r.AA 1");
	}
}
