#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Strings/String.h>
#include <Passes/HairBsdfTest.CsHairBsdfIntegrate.g.h>
#include <gtest/gtest.h>
#include <cmath>
#include <cstdint>
#include <cstdio>
#include <cstring>
#include <memory>
#include <vector>

// 髪の BSDF(ZnShaders/Shading/Hair.slang)の式の検証(Docs/Design/StrandHair.md §5.2 / §12 の白炉テスト)。
// 光の向きの全球で数値積分した反射率が、白い髪で約 1・暗い髪では表面の反射だけ、になること。ローブの位置と向きが設計どおりであること。
namespace zen::test
{
	namespace
	{
		using HairBsdfTestConstants = generated::targets::windows_dx12::gHairBsdfTestCB;

		struct BsdfCase final
		{
			float baseColor[3]{ 1.0f, 1.0f, 1.0f };
			float roughness{ 0.5f };
			float sinThetaV{ 0.0f };
			float cuticleShift{ 0.035f };
			float pad[2]{};
		};
		static_assert(sizeof(BsdfCase) == 32);

		struct BsdfResult final
		{
			float total[3]{};
			float peakSinThetaL{ 0.0f };
			float lobeIntegral[3]{}; // R / TT / TRT(緑チャネル)
			float backlitOverFrontlit{ 0.0f };
			float pad[3]{};
			float maxValue{ 0.0f };
		};
		static_assert(sizeof(BsdfResult) == 48);

		class HairBsdfTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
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
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.HairBsdfTest", "CsHairBsdfIntegrate");
				desc.debugName = u8"HairBsdfTestPipeline";
				_pipeline = _psoCache->GetOrCreate(desc);
				ASSERT_TRUE(_pipeline.IsValid()) << "Passes.HairBsdfTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] std::vector<BsdfResult> Integrate(const std::vector<BsdfCase>& cases, const uint32_t steps = 256)
			{
				const size_t caseBytes{ cases.size() * sizeof(BsdfCase) };
				const size_t resultBytes{ cases.size() * sizeof(BsdfResult) };
				const rhi::BufferHandle caseBuffer{ _device->CreateBuffer({ .sizeInBytes = caseBytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairBsdfTestCases" }) };
				_buffers.push_back(caseBuffer);
				{
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = caseBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairBsdfTestStaging" }) };
					std::memcpy(_device->GetMappedAddress(staging), cases.data(), caseBytes);
					rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
					context->CopyBuffer(caseBuffer, 0, staging, 0, caseBytes);
					context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
					rhi::CommandContext* contexts[]{ context };
					_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
					_device->DestroyBuffer(staging);
				}
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = resultBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairBsdfTestReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGBufferHandle caseHandle{ graph.ImportBuffer(u8"HairBsdfTestCases", caseBuffer, _device->GetBufferDesc(caseBuffer),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					rhi::BufferDesc resultDesc{};
					resultDesc.sizeInBytes = resultBytes;
					resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
					resultDesc.memory = rhi::MemoryAccess::GpuOnly;
					const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"HairBsdfTestResults", resultDesc) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HairBsdfTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };

					struct IntegrateData
					{
						RGBufferReadAccess cases{};
						RGBufferWriteAccess results{};
					};
					graph.AddComputePass<IntegrateData>(u8"HairBsdfTestIntegrate",
						[&](ComputePassBuilder& builder, IntegrateData& data)
						{
							data.cases = builder.Read(caseHandle, rhi::PipelineAccess::SrvCompute);
							data.results = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
						},
						[device = _device.get(), pipeline = _pipeline, count = static_cast<uint32_t>(cases.size()), steps](
							const RenderGraphRegistry& registry, const IntegrateData& data, rhi::CommandContext& ctx)
						{
							HairBsdfTestConstants constants{};
							constants.casesSrv = registry.GetSrvIndex(data.cases);
							constants.resultUav = registry.GetUavIndex(data.results);
							constants.count = count;
							constants.steps = steps;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch(count, 1, 1);
						});
					struct CopyData
					{
						RGBufferReadAccess results{};
					};
					graph.AddComputePass<CopyData>(u8"HairBsdfTestReadbackCopy",
						[&](ComputePassBuilder& builder, CopyData& data)
						{
							data.results = builder.Read(resultHandle, rhi::PipelineAccess::CopySrc);
							(void)builder.Write(readbackHandle, rhi::PipelineAccess::CopyDst);
						},
						[readback, resultBytes](const RenderGraphRegistry& registry, const CopyData& data, rhi::CommandContext& ctx)
						{
							ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.results), 0, resultBytes);
						});
					graph.Compile();
					_device->WaitCpu(graph.Execute());
				}
				_device->EndFrame();
				_device->WaitIdle();

				std::vector<BsdfResult> results(cases.size());
				std::memcpy(results.data(), _device->GetMappedAddress(readback), resultBytes);
				_device->DestroyBuffer(readback);
				return results;
			}

			[[nodiscard]] static BsdfCase MakeCase(const float r, const float g, const float b, const float roughness,
				const float sinThetaV = 0.0f)
			{
				BsdfCase c{};
				c.baseColor[0] = r; c.baseColor[1] = g; c.baseColor[2] = b;
				c.roughness = roughness;
				c.sinThetaV = sinThetaV;
				return c;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _pipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
		};
	}

	/**
	* 白炉: 全球で積分した反射率は、白い髪で約 1(作りも大きく失いもしない)、暗い髪では表面の反射(R)だけが残る。
	* 粗さ・視線の傾きを変えても 1 を大きく超えない(エネルギーを作らない)。色が濃いほど小さい。
	*/
	TEST_F(HairBsdfTest, FurnaceReflectanceIsBoundedAndFollowsTheColor)
	{
		const std::vector<BsdfCase> cases{
			MakeCase(1.0f, 1.0f, 1.0f, 0.5f),          // 0: 白
			MakeCase(0.001f, 0.001f, 0.001f, 0.5f),    // 1: 黒
			MakeCase(0.4f, 0.2f, 0.1f, 0.5f),          // 2: 茶
			MakeCase(1.0f, 1.0f, 1.0f, 0.2f),          // 3: 白・滑らか
			MakeCase(1.0f, 1.0f, 1.0f, 0.9f),          // 4: 白・粗い
			MakeCase(1.0f, 1.0f, 1.0f, 0.5f, 0.5f),    // 5: 白・視線を 30° 傾ける
			MakeCase(1.0f, 1.0f, 1.0f, 0.5f, -0.7f),   // 6: 白・逆向きに 44° 傾ける
		};
		const std::vector<BsdfResult> results{ Integrate(cases) };
		for (size_t i{ 0 }; i < results.size(); ++i)
		{
			std::printf("[hairbsdf] case %zu: total (%.4f, %.4f, %.4f)  R %.4f  TT %.4f  TRT %.4f  max %.3f\n", i,
				results[i].total[0], results[i].total[1], results[i].total[2],
				results[i].lobeIntegral[0], results[i].lobeIntegral[1], results[i].lobeIntegral[2], results[i].maxValue);
			for (uint32_t c{ 0 }; c < 3; ++c)
			{
				ASSERT_TRUE(std::isfinite(results[i].total[c])) << "条件 " << i;
				EXPECT_GE(results[i].total[c], 0.0f) << "条件 " << i;
				// エネルギーを作らない(近似の式なので厳密に 1 以下ではない。15% まで許す)。
				EXPECT_LT(results[i].total[c], 1.15f) << "条件 " << i;
			}
			ASSERT_TRUE(std::isfinite(results[i].maxValue));
			EXPECT_GT(results[i].maxValue, 0.0f);
		}
		// 白い髪(正面): 大きく失わない。内訳は透過(TT)が主。
		EXPECT_GT(results[0].total[1], 0.8f);
		EXPECT_GT(results[0].lobeIntegral[1], results[0].lobeIntegral[0]);
		// 黒い髪: 内部反射は吸収で消え、透過も白い髪の 1/20 以下になる(繊維の縁をかすめる短い経路のぶんだけ残る =
		// 式の性質。実測 0.033)。表面の反射は色に依らない(白い髪の R と同じ)。
		EXPECT_LT(results[1].lobeIntegral[1], results[0].lobeIntegral[1] * 0.05f);
		EXPECT_LT(results[1].lobeIntegral[2], 0.01f);
		EXPECT_NEAR(results[1].lobeIntegral[0], results[0].lobeIntegral[0], 1.0e-4f);
		EXPECT_NEAR(results[1].total[1], results[1].lobeIntegral[0] + results[1].lobeIntegral[1] + results[1].lobeIntegral[2], 1.0e-3f);
		EXPECT_GT(results[1].total[1], 0.02f);
		EXPECT_LT(results[1].total[1], 0.25f);
		// 茶: 白と黒の間で、赤 > 緑 > 青(髪色が透過光に乗る)。
		EXPECT_GT(results[2].total[0], results[2].total[1]);
		EXPECT_GT(results[2].total[1], results[2].total[2]);
		EXPECT_LT(results[2].total[0], results[0].total[0]);
		EXPECT_GT(results[2].total[2], results[1].total[2]);
	}

	/**
	* ローブの位置と向き: 表面の反射(R)の縦方向のピークは、鏡面方向からキューティクルの傾きぶんずれる(sinθL = −sinθV − 2α)。
	* 透過(TT)は逆光に集中する(順光ではほぼ 0)。
	*/
	TEST_F(HairBsdfTest, HighlightShiftAndBacklightDirection)
	{
		constexpr float kShift{ 0.035f };
		const std::vector<BsdfCase> cases{
			MakeCase(0.001f, 0.001f, 0.001f, 0.3f, 0.0f),
			MakeCase(0.001f, 0.001f, 0.001f, 0.3f, 0.3f),
			MakeCase(0.001f, 0.001f, 0.001f, 0.3f, -0.4f),
			MakeCase(0.8f, 0.6f, 0.4f, 0.4f, 0.0f),
		};
		const std::vector<BsdfResult> results{ Integrate(cases, 512) };
		// 分割 512 = sinθL の刻み 0.0039。
		EXPECT_NEAR(results[0].peakSinThetaL, -2.0f * kShift, 0.006f);
		EXPECT_NEAR(results[1].peakSinThetaL, -0.3f - 2.0f * kShift, 0.006f);
		EXPECT_NEAR(results[2].peakSinThetaL, 0.4f - 2.0f * kShift, 0.006f);
		EXPECT_GT(results[3].backlitOverFrontlit, 100.0f) << "透過(TT)が逆光に集中していない";
	}
}
