#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <Passes/ObjectTransformTest.CsObjectTransformTest.g.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// マテリアルのオブジェクトの文脈の変換(ZnShaders/Scene/ZenMaterial.slang。Docs/Design/MaterialObjectContext.md §3 / §4)。
// 一般の逆変換が非一様・負のスケール・せん断で往復し、小さい / 大きい一様スケールを特異と誤らず、ゼロスケール・ほぼ特異では 0 を返すこと。
namespace zen::test
{
	namespace
	{
		using ObjectTransformTestConstants = generated::targets::windows_dx12::gObjectTransformTestCB;

		struct TransformCase final
		{
			Vector4f rows[3]{};
			Vector4f point{};
		};
		static_assert(sizeof(TransformCase) == 64);

		struct TransformResult final
		{
			float objectPosition[4]{};
			float objectVector[4]{};
			float roundTrip[4]{};
		};
		static_assert(sizeof(TransformResult) == 48);

		[[nodiscard]] TransformCase MakeCase(const Matrix44f& model, const Vector3f& point)
		{
			TransformCase c{};
			for (int32_t i = 0; i < 3; ++i)
			{
				c.rows[i] = model.GetRow(i);
			}
			c.point = Vector4f{ point.GetX(), point.GetY(), point.GetZ(), 1.0f };
			return c;
		}

		class ObjectTransformTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_device = rhi::CreateDevice(rhi::DeviceDesc{ .validationLevel = rhi::ValidationLevel::DebugLayer,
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
				desc.computeShader = _shaders->GetBytecode("Passes.ObjectTransformTest", "CsObjectTransformTest");
				desc.debugName = u8"ObjectTransformTestPipeline";
				_pipeline = _psoCache->GetOrCreate(desc);
				ASSERT_TRUE(_pipeline.IsValid()) << "Passes.ObjectTransformTest の PSO を作れない(シェーダの欠落・コンパイル失敗)";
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

			[[nodiscard]] std::vector<TransformResult> Evaluate(const std::vector<TransformCase>& cases)
			{
				const size_t caseBytes{ cases.size() * sizeof(TransformCase) };
				const size_t resultBytes{ cases.size() * sizeof(TransformResult) };
				const rhi::BufferHandle caseBuffer{ _device->CreateBuffer({ .sizeInBytes = caseBytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"ObjectTransformTestCases" }) };
				_buffers.push_back(caseBuffer);
				{
					const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = caseBytes,
						.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"ObjectTransformTestStaging" }) };
					std::memcpy(_device->GetMappedAddress(staging), cases.data(), caseBytes);
					rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
					context->CopyBuffer(caseBuffer, 0, staging, 0, caseBytes);
					context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
					rhi::CommandContext* contexts[]{ context };
					_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
					_device->DestroyBuffer(staging);
				}
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = resultBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"ObjectTransformTestReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const RGBufferHandle caseHandle{ graph.ImportBuffer(u8"ObjectTransformTestCases", caseBuffer, _device->GetBufferDesc(caseBuffer),
						rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute) };
					rhi::BufferDesc resultDesc{};
					resultDesc.sizeInBytes = resultBytes;
					resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
					resultDesc.memory = rhi::MemoryAccess::GpuOnly;
					const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"ObjectTransformTestResults", resultDesc) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"ObjectTransformTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };

					struct EvaluateData
					{
						RGBufferReadAccess cases{};
						RGBufferWriteAccess results{};
					};
					graph.AddComputePass<EvaluateData>(u8"ObjectTransformTestEvaluate",
						[&](ComputePassBuilder& builder, EvaluateData& data)
						{
							data.cases = builder.Read(caseHandle, rhi::PipelineAccess::SrvCompute);
							data.results = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
						},
						[device = _device.get(), pipeline = _pipeline, count = static_cast<uint32_t>(cases.size())](
							const RenderGraphRegistry& registry, const EvaluateData& data, rhi::CommandContext& ctx)
						{
							ObjectTransformTestConstants constants{};
							constants.casesSrv = registry.GetSrvIndex(data.cases);
							constants.resultUav = registry.GetUavIndex(data.results);
							constants.count = count;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch(count, 1, 1);
						});
					struct CopyData
					{
						RGBufferReadAccess results{};
					};
					graph.AddComputePass<CopyData>(u8"ObjectTransformTestReadbackCopy",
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

				std::vector<TransformResult> results(cases.size());
				std::memcpy(results.data(), _device->GetMappedAddress(readback), resultBytes);
				_device->DestroyBuffer(readback);
				return results;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			rhi::PipelineHandle _pipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		// 期待値: CPU の逆行列(別実装)で A⁻¹(p − t) と A⁻¹p。
		void ExpectInverse(const Matrix44f& model, const Vector3f& point, const TransformResult& result, const float scaleOfInverse)
		{
			const Matrix44f inverse{ model.InverseFast() };
			const Vector4f expectedPosition{ inverse * Vector4f{ point.GetX(), point.GetY(), point.GetZ(), 1.0f } };
			const Vector4f expectedVector{ inverse * Vector4f{ point.GetX(), point.GetY(), point.GetZ(), 0.0f } };
			const float expectedPositionXyz[3]{ expectedPosition.GetX(), expectedPosition.GetY(), expectedPosition.GetZ() };
			const float expectedVectorXyz[3]{ expectedVector.GetX(), expectedVector.GetY(), expectedVector.GetZ() };
			const float pointXyz[3]{ point.GetX(), point.GetY(), point.GetZ() };
			for (int32_t i = 0; i < 3; ++i)
			{
				const float tolerance{ 1.0e-4f * (std::max)(1.0f, scaleOfInverse) };
				EXPECT_NEAR(result.objectPosition[i], expectedPositionXyz[i], tolerance) << "WorldToObjectPosition 成分 " << i;
				EXPECT_NEAR(result.objectVector[i], expectedVectorXyz[i], tolerance) << "WorldToObjectVector 成分 " << i;
				EXPECT_NEAR(result.roundTrip[i], pointXyz[i], 1.0e-3f) << "ワールド → オブジェクト → ワールドの往復 成分 " << i;
			}
		}
	}

	/**
	* 正則な変換: 回転 + 非一様スケール + 平行移動、負のスケール(鏡映)、せん断、小さい / 大きい一様スケール。
	* 転置(逆の代わりに転置を使う)や平行移動の取り違えは、回転・せん断の条件で値が変わって落ちる。
	*/
	TEST_F(ObjectTransformTest, GeneralInverseRoundTripsAndKeepsUniformScales)
	{
		const Vector3f point{ 0.7f, -1.3f, 2.1f };
		const Vector3f translation{ 1.5f, -2.0f, 0.25f };
		const Matrix44f rotated{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 2.0f, 0.5f, 3.0f }, Quaternion::FromRotationZ(Math::Pi / 6.0f), translation) };
		const Matrix44f mirrored{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ -1.0f, 2.0f, 1.0f }, Quaternion::FromRotationY(0.7f), translation) };
		const Matrix44f sheared{ Matrix44f::FromRows(
			Vector4f{ 1.0f, 0.5f, 0.0f, 1.0f },
			Vector4f{ 0.0f, 1.0f, 0.0f, 2.0f },
			Vector4f{ 0.3f, 0.0f, 1.0f, 3.0f },
			Vector4f{ 0.0f, 0.0f, 0.0f, 1.0f }) };
		const Matrix44f tiny{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0e-3f, 1.0e-3f, 1.0e-3f }, Quaternion::FromRotationZ(0.3f), Vector3f{ 0.001f, 0.002f, 0.003f }) };
		const Matrix44f huge{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0e3f, 1.0e3f, 1.0e3f }, Quaternion::FromRotationY(-0.5f), Vector3f{ 100.0f, 0.0f, -50.0f }) };

		// 小さいスケールの点は大きさを揃える(往復の誤差を測れる範囲に置く)。
		const Vector3f tinyPoint{ 0.0017f, 0.0011f, 0.0042f };
		const std::vector<TransformCase> cases{
			MakeCase(rotated, point), MakeCase(mirrored, point), MakeCase(sheared, point),
			MakeCase(tiny, tinyPoint), MakeCase(huge, point) };
		const std::vector<TransformResult> results{ Evaluate(cases) };
		ASSERT_EQ(results.size(), cases.size());

		{
			SCOPED_TRACE("回転 + 非一様スケール");
			ExpectInverse(rotated, point, results[0], 2.0f);
		}
		{
			SCOPED_TRACE("負のスケール");
			ExpectInverse(mirrored, point, results[1], 1.0f);
		}
		{
			SCOPED_TRACE("せん断");
			ExpectInverse(sheared, point, results[2], 2.0f);
		}
		{
			// 行列式 1e-9 でも特異ではない(判定は列の長さで割った無次元の量)。逆は 1000 倍なので誤差も相対で見る。
			SCOPED_TRACE("小さい一様スケール 1e-3");
			ExpectInverse(tiny, tinyPoint, results[3], 1.0e3f);
			EXPECT_GT(std::abs(results[3].objectVector[0]) + std::abs(results[3].objectVector[1]), 0.5f) << "特異と誤って 0 を返した";
		}
		{
			SCOPED_TRACE("大きい一様スケール 1e3");
			ExpectInverse(huge, point, results[4], 1.0f);
		}
	}

	/** ゼロスケール(1 軸 0)とほぼ特異(2 列がほぼ平行)では 0 ベクトルを返す(NaN・巨大値を出さない)。 */
	TEST_F(ObjectTransformTest, SingularTransformsReturnZero)
	{
		const Vector3f point{ 0.7f, -1.3f, 2.1f };
		const Matrix44f zeroScale{ Matrix44f::FromScaleRotationTranslation(
			Vector3f{ 1.0f, 1.0f, 0.0f }, Quaternion::FromRotationZ(0.3f), Vector3f{ 1.0f, 2.0f, 3.0f }) };
		const Matrix44f nearlyParallel{ Matrix44f::FromRows(
			Vector4f{ 1.0f, 1.0f, 0.0f, 0.0f },
			Vector4f{ 0.0f, 1.0e-8f, 0.0f, 0.0f },
			Vector4f{ 0.0f, 0.0f, 1.0f, 0.0f },
			Vector4f{ 0.0f, 0.0f, 0.0f, 1.0f }) };
		const std::vector<TransformResult> results{ Evaluate({ MakeCase(zeroScale, point), MakeCase(nearlyParallel, point) }) };
		ASSERT_EQ(results.size(), 2u);
		for (const TransformResult& result : results)
		{
			for (int32_t i = 0; i < 3; ++i)
			{
				EXPECT_EQ(result.objectPosition[i], 0.0f) << "成分 " << i;
				EXPECT_EQ(result.objectVector[i], 0.0f) << "成分 " << i;
			}
		}
	}
}
