// 出力のディザ(Docs/Design/HdrOutput.md §12)。
//  - 表(BlueNoise64.inl): 各値が同じ回数(一様分布)・低い周波数の成分が白色雑音よりずっと小さい(ブルーノイズ)。
//  - 式(OutputDitherMath.h): 三角分布の写像の範囲・平均 0・分散 1/6、端(0 / 1)はそのまま、模様のずらしはフレーム番号だけで決まる。
//  - GPU(TonemapPass): ゆるいランプが、ディザ無しでは数段の階段・ディザ有りでは列の平均が細かい段で単調に増える(帯が消える)。
//    各画素はディザ無しの値から ±1 段以内。黒は黒のまま。同じフレームは同じ画・ずらし有りはフレームで変わる・ずらし無しは変わらない。
//    8 bit(1/255)と 10 bit(1/1023)の両方。
#include "Post/TonemapPass.h"
#include <ZnRenderer/PostProcess/OutputDitherMath.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <set>
#include <vector>

namespace zen::test
{
	namespace
	{
#include "Post/BlueNoise64.inl" // kBlueNoise64(生成物)

		// float → half(最近接。入力の HDR 値を作るだけ)。
		uint16_t FloatToHalf(const float value)
		{
			uint32_t f{};
			std::memcpy(&f, &value, 4);
			const uint32_t sign{ (f >> 16) & 0x8000u };
			const int32_t exp{ static_cast<int32_t>((f >> 23) & 0xFF) - 127 + 15 };
			const uint32_t mant{ f & 0x7FFFFFu };
			if (exp <= 0) { return static_cast<uint16_t>(sign); }
			if (exp >= 31) { return static_cast<uint16_t>(sign | 0x7C00u); }
			uint32_t half{ sign | (static_cast<uint32_t>(exp) << 10) | (mant >> 13) };
			if ((mant & 0x1FFFu) > 0x1000u || ((mant & 0x1FFFu) == 0x1000u && (half & 1u))) { ++half; }
			return static_cast<uint16_t>(half);
		}

		constexpr uint32_t kSize{ 64 }; // 64 × 4 B = 256 B = 読み戻しの行ピッチ整列

		class OutputDitherGpuTest : public ::testing::Test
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
				(void)ConsoleRegistry::Get().Execute(u8"r.Tonemap 2");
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

			/** 横方向の HDR の無彩色ランプ(x の関数。各列は一様)をトーンマップし、R のコード値(8 bit / 10 bit)を返す。 */
			[[nodiscard]] std::vector<uint32_t> Run(const float hdrLeft, const float hdrRight, const rhi::TextureFormat format,
				const OutputDitherSettings& dither)
			{
				rhi::TextureCreateDesc srcDesc{};
				srcDesc.width = kSize;
				srcDesc.height = kSize;
				srcDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
				srcDesc.usage = rhi::TextureUsage::ShaderResource | rhi::TextureUsage::CopyDestination;
				srcDesc.debugName = u8"OutputDitherTestHdr";
				const rhi::TextureHandle hdr{ _device->CreateTexture(srcDesc) };
				{
					const rhi::TextureUploadLayout layout{ _device->GetTextureUploadLayout(hdr, 0) };
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = layout.totalBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"OutputDitherTestStaging" }) };
					uint8_t* mapped{ static_cast<uint8_t*>(_device->GetMappedAddress(staging)) };
					for (uint32_t y{ 0 }; y < kSize; ++y)
					{
						for (uint32_t x{ 0 }; x < kSize; ++x)
						{
							const float t{ static_cast<float>(x) / static_cast<float>(kSize - 1) };
							const uint16_t v{ FloatToHalf(hdrLeft + (hdrRight - hdrLeft) * t) };
							const uint16_t texel[4]{ v, v, v, FloatToHalf(1.0f) };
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
				constexpr uint32_t kRowPitch{ kSize * 4 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = kRowPitch * kSize,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"OutputDitherTestReadback" }) };
				{
					TonemapPass tonemap{ *_device, *_shaders, *_psoCache };
					_device->BeginFrame();
					RenderGraph graph{ *_device, *_pool };
					const RGTextureHandle rgHdr{ graph.ImportTexture(u8"OutputDitherTestHdr", hdr, _device->GetTextureDesc(hdr),
						rhi::PipelineAccess::SrvPixel, rhi::PipelineAccess::SrvPixel) };
					const RGTextureHandle ldr{ tonemap.AddPass(graph, rgHdr, kSize, kSize, RGBufferHandle{}, 1.0f, 0.0f, nullptr, {}, format, dither) };
					EXPECT_EQ(graph.GetTextureDesc(ldr).format, format);
					struct ReadbackData { RGTextureSRV ldr{}; };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"OutputDitherTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = kRowPitch * kSize, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					graph.AddComputePass<ReadbackData>(u8"OutputDitherTestReadbackCopy",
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
				std::vector<uint32_t> codes(static_cast<size_t>(kSize) * kSize);
				const uint8_t* mapped{ static_cast<const uint8_t*>(_device->GetMappedAddress(readback)) };
				for (size_t i{ 0 }; i < codes.size(); ++i)
				{
					uint32_t packed{ 0 };
					std::memcpy(&packed, mapped + i * 4, 4);
					codes[i] = format == rhi::TextureFormat::R10G10B10A2_Unorm ? (packed & 0x3FFu) : ((packed >> 16) & 0xFFu); // R
				}
				_device->DestroyBuffer(readback);
				_device->DestroyTexture(hdr);
				return codes;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
		};
	}

	TEST(OutputDither, BlueNoiseTableIsUniformAndBlue)
	{
		uint32_t counts[256]{};
		double mean{ 0.0 };
		for (const uint8_t v : kBlueNoise64)
		{
			++counts[v];
			mean += v;
		}
		for (uint32_t v{ 0 }; v < 256; ++v)
		{
			ASSERT_EQ(counts[v], 16u) << "値 " << v << " の回数(一様分布でない)";
		}
		mean /= 4096.0;
		double variance{ 0.0 };
		for (const uint8_t v : kBlueNoise64) { variance += (v - mean) * (v - mean); }
		variance /= 4096.0;
		// 低い周波数(0 < |k| ≤ 4 周期 / 64 画素)のパワーの平均。白色雑音なら N × 分散 前後。
		double lowPower{ 0.0 };
		uint32_t lowCount{ 0 };
		for (int32_t ky{ -4 }; ky <= 4; ++ky)
		{
			for (int32_t kx{ -4 }; kx <= 4; ++kx)
			{
				if ((kx == 0 && ky == 0) || kx * kx + ky * ky > 16) { continue; }
				double re{ 0.0 };
				double im{ 0.0 };
				for (uint32_t y{ 0 }; y < 64; ++y)
				{
					for (uint32_t x{ 0 }; x < 64; ++x)
					{
						const double phase{ -2.0 * static_cast<double>(Math::Pi) * (kx * static_cast<double>(x) + ky * static_cast<double>(y)) / 64.0 };
						const double v{ kBlueNoise64[y * 64 + x] - mean };
						re += v * std::cos(phase);
						im += v * std::sin(phase);
					}
				}
				lowPower += re * re + im * im;
				++lowCount;
			}
		}
		lowPower /= lowCount;
		const double whitePower{ 4096.0 * variance };
		std::printf("[OutputDither] 低域のパワー / 白色雑音 = %.6f\n", lowPower / whitePower);
		EXPECT_LT(lowPower / whitePower, 0.01) << "低い周波数の成分が大きい(ブルーノイズでない)";
	}

	TEST(OutputDither, TriangularMappingAndEndsAndFrameOffset)
	{
		double sum{ 0.0 };
		double sumSq{ 0.0 };
		float previous{ -2.0f };
		for (uint32_t v{ 0 }; v < 256; ++v)
		{
			const float n{ outputdither::Triangular(outputdither::NoiseToUniform(static_cast<uint8_t>(v))) };
			ASSERT_GE(n, -1.0f);
			ASSERT_LE(n, 1.0f);
			ASSERT_GT(n, previous) << "単調でない";
			previous = n;
			sum += n;
			sumSq += static_cast<double>(n) * n;
		}
		EXPECT_NEAR(sum / 256.0, 0.0, 1.0e-6) << "平均が 0 でない(明るさが偏る)";
		EXPECT_NEAR(sumSq / 256.0, 1.0 / 6.0, 0.005) << "三角分布の分散(1/6)でない";
		// 端はそのまま(真っ黒・真っ白を濁らせない)。1 段より内側は全振幅。
		for (const float u : { 0.01f, 0.5f, 0.99f })
		{
			EXPECT_EQ(outputdither::Apply(0.0f, u, 255.0f), 0.0f);
			EXPECT_EQ(outputdither::Apply(1.0f, u, 255.0f), 1.0f);
		}
		EXPECT_NEAR(outputdither::Apply(0.5f, 0.999f, 255.0f) - 0.5f, outputdither::Triangular(0.999f) / 255.0f, 1.0e-6);
		// 模様のずらし: フレーム番号だけで決まる。固定なら 0。
		const outputdither::Offset a{ outputdither::FrameOffset(17, true) };
		const outputdither::Offset b{ outputdither::FrameOffset(17, true) };
		const outputdither::Offset c{ outputdither::FrameOffset(18, true) };
		EXPECT_EQ(a.x, b.x);
		EXPECT_EQ(a.y, b.y);
		EXPECT_TRUE(a.x != c.x || a.y != c.y);
		EXPECT_EQ(outputdither::FrameOffset(17, false).x, 0u);
		EXPECT_EQ(outputdither::FrameOffset(17, false).y, 0u);
	}

	TEST_F(OutputDitherGpuTest, RampLosesBandsWithinOneStep)
	{
		struct FormatCase final
		{
			rhi::TextureFormat format;
			float hdrLeft;
			float hdrRight;
		};
		// 出力で数段しか変わらないゆるいランプ(暗部)。10 bit は段が 4 倍細かいので幅を狭くする。
		const FormatCase cases[]{
			{ rhi::TextureFormat::B8G8R8A8_Unorm, 0.020f, 0.023f },
			{ rhi::TextureFormat::R10G10B10A2_Unorm, 0.020f, 0.0208f },
		};
		for (const FormatCase& formatCase : cases)
		{
			const bool tenBit{ formatCase.format == rhi::TextureFormat::R10G10B10A2_Unorm };
			OutputDitherSettings off{};
			OutputDitherSettings on{};
			on.enabled = true;
			on.frameIndex = 5;
			const std::vector<uint32_t> plain{ Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, off) };
			const std::vector<uint32_t> dithered{ Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, on) };

			std::set<uint32_t> plainLevels{};
			std::vector<double> columnMean(kSize, 0.0);
			uint32_t beyondOneStep{ 0 };
			uint32_t changed{ 0 };
			for (uint32_t y{ 0 }; y < kSize; ++y)
			{
				for (uint32_t x{ 0 }; x < kSize; ++x)
				{
					const uint32_t p{ plain[y * kSize + x] };
					const uint32_t d{ dithered[y * kSize + x] };
					plainLevels.insert(p);
					columnMean[x] += static_cast<double>(d) / kSize;
					beyondOneStep += (d > p + 1 || d + 1 < p) ? 1u : 0u;
					changed += d != p ? 1u : 0u;
				}
			}
			// 列の平均の細かさ: 平均値を 1/16 段で量子化した値の種類の数(階段なら段の数しか出ない)。
			std::set<int64_t> meanLevels{};
			uint32_t decreases{ 0 };
			for (uint32_t x{ 0 }; x < kSize; ++x)
			{
				meanLevels.insert(static_cast<int64_t>(std::floor(columnMean[x] * 16.0)));
				if (x >= 4 && columnMean[x] + 0.35 < columnMean[x - 4]) { ++decreases; } // 4 列離れて明確に下がる = 単調でない
			}
			std::printf("[OutputDither] %s: ディザ無しの段 %zu / ディザ有りの列平均の種類 %zu / 変わった画素 %u / ±1 段を超えた画素 %u\n",
				tenBit ? "10 bit" : "8 bit", plainLevels.size(), meanLevels.size(), changed, beyondOneStep);
			ASSERT_GE(plainLevels.size(), 2u) << "ランプが 1 段に収まっている(テストの前提が崩れている)";
			ASSERT_LE(plainLevels.size(), 6u) << "ランプの幅が広すぎる(帯の検査にならない)";
			EXPECT_EQ(beyondOneStep, 0u) << "ディザが ±1 段を超えた";
			EXPECT_GT(changed, kSize * kSize / 10u) << "ディザが掛かっていない";
			EXPECT_GE(meanLevels.size(), plainLevels.size() * 4u) << "列の平均が細かくならない(帯が残る)";
			EXPECT_EQ(decreases, 0u) << "列の平均が単調に増えない(明るさが偏る)";

			// 同じフレームは同じ画・ずらし有りは別のフレームで変わる・ずらし無しは変わらない。
			EXPECT_EQ(Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, on), dithered) << "同じフレームで画が変わった";
			OutputDitherSettings nextFrame{ on };
			nextFrame.frameIndex = 6;
			EXPECT_NE(Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, nextFrame), dithered) << "模様がフレームで動かない";
			OutputDitherSettings fixedA{ on };
			fixedA.animate = false;
			OutputDitherSettings fixedB{ fixedA };
			fixedB.frameIndex = 6;
			EXPECT_EQ(Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, fixedA),
				Run(formatCase.hdrLeft, formatCase.hdrRight, formatCase.format, fixedB)) << "固定の模様がフレームで変わった";
		}
	}

	TEST_F(OutputDitherGpuTest, BlackStaysBlack)
	{
		OutputDitherSettings on{};
		on.enabled = true;
		for (const rhi::TextureFormat format : { rhi::TextureFormat::B8G8R8A8_Unorm, rhi::TextureFormat::R10G10B10A2_Unorm })
		{
			const std::vector<uint32_t> codes{ Run(0.0f, 0.0f, format, on) };
			EXPECT_TRUE(std::all_of(codes.begin(), codes.end(), [](const uint32_t c) { return c == 0u; })) << "黒がディザで浮いた";
		}
	}
}
