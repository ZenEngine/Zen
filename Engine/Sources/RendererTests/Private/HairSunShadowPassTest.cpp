#include "Hair/HairSunShadowPass.h"
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphPool.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Math/Matrix44.h>
#include <ZnCore/Strings/String.h>
#include <gtest/gtest.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// ZenShaderCompiler 生成のパス定数ミラー。
#include <Passes/HairShadowTest.CsHairShadowQuery.g.h>

// 髪の太陽の層付きシャドウタイル(Passes/HairShadow.slang → HairSunShadowPass)と、受ける側(HairSunShadow)の GPU 検証
// (Docs/Design/StrandHair.md §6.3 / §6.4)。
namespace zen::test
{
	namespace
	{
		constexpr float kBoundsMin{ -1.0f };
		constexpr float kBoundsMax{ 1.0f };
		constexpr float kMaxRadius{ 0.004f };

		[[nodiscard]] uint16_t Quantize(const float value)
		{
			return static_cast<uint16_t>(std::lround((value - kBoundsMin) / (kBoundsMax - kBoundsMin) * 65535.0f));
		}
		[[nodiscard]] HairPackedPoint MakePoint(const float x, const float y, const float z, const uint8_t radius)
		{
			HairPackedPoint p{};
			p.x = Quantize(x);
			p.y = Quantize(y);
			p.z = Quantize(z);
			p.radius = radius;
			return p;
		}

		struct Query final
		{
			float x, y, z;
			uint32_t exclude;
		};

		class HairSunShadowPassTest : public ::testing::Test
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
				_pass = std::make_unique<HairSunShadowPass>(*_device, *_shaders, *_psoCache);
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.HairShadowTest", "CsHairShadowQuery");
				desc.debugName = u8"HairShadowQueryPipeline";
				_queryPipeline = _psoCache->GetOrCreate(desc);
			}

			void TearDown() override
			{
				if (!_device)
				{
					return;
				}
				_device->WaitIdle();
				_pass.reset();
				for (const rhi::BufferHandle buffer : _buffers) { _device->DestroyBuffer(buffer); }
				_psoCache.reset();
				for (const String& message : _device->DrainValidationMessages())
				{
					const char* text{ AsChar(message.c_str()) };
					if (std::strstr(text, "WARNING") != nullptr) { continue; }
					ADD_FAILURE() << text;
				}
			}

			[[nodiscard]] rhi::BufferHandle Upload(const void* data, const size_t bytes)
			{
				const rhi::BufferHandle buffer{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst,
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairShadowTestBuffer" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairShadowTestStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			/** グルーム(ストランドの点の列の列)を GPU へ上げ、インスタンス(境界 = 点の箱)を作る。 */
			struct Groom final
			{
				rhi::BufferHandle points{};
				rhi::BufferHandle strands{};
				rhi::BufferHandle clusters{};
				uint32_t strandCount{ 0 };
				Vector3f center{};
				float radius{ 0.0f };
				float strength{ 1.0f };
			};
			[[nodiscard]] Groom UploadGroom(const std::vector<std::vector<HairPackedPoint>>& strandPoints, const float strength = 1.0f)
			{
				std::vector<HairPackedPoint> points{};
				std::vector<HairStrandGpu> strands{};
				uint32_t segmentCount{ 0 };
				float lo[3]{ 1.0e30f, 1.0e30f, 1.0e30f };
				float hi[3]{ -1.0e30f, -1.0e30f, -1.0e30f };
				for (size_t i{ 0 }; i < strandPoints.size(); ++i)
				{
					HairStrandGpu strand{};
					strand.pointOffset = static_cast<uint32_t>(points.size());
					strand.segmentOffset = segmentCount;
					strand.packed = HairStrandGpu::Pack(static_cast<uint32_t>(strandPoints[i].size()), 0);
					strand.random = (static_cast<float>(i) + 0.5f) / static_cast<float>(strandPoints.size());
					strands.push_back(strand);
					for (const HairPackedPoint& p : strandPoints[i])
					{
						const float xyz[3]{ kBoundsMin + static_cast<float>(p.x) / 65535.0f * (kBoundsMax - kBoundsMin),
							kBoundsMin + static_cast<float>(p.y) / 65535.0f * (kBoundsMax - kBoundsMin),
							kBoundsMin + static_cast<float>(p.z) / 65535.0f * (kBoundsMax - kBoundsMin) };
						for (uint32_t axis{ 0 }; axis < 3; ++axis)
						{
							lo[axis] = (std::min)(lo[axis], xyz[axis]);
							hi[axis] = (std::max)(hi[axis], xyz[axis]);
						}
					}
					points.insert(points.end(), strandPoints[i].begin(), strandPoints[i].end());
					segmentCount += static_cast<uint32_t>(strandPoints[i].size()) - 1;
				}
				const HairClusterBoundsGpu cluster{ { kBoundsMin, kBoundsMin, kBoundsMin }, { kBoundsMax, kBoundsMax, kBoundsMax } };
				Groom groom{};
				groom.points = Upload(points.data(), points.size() * sizeof(HairPackedPoint));
				groom.strands = Upload(strands.data(), strands.size() * sizeof(HairStrandGpu));
				groom.clusters = Upload(&cluster, sizeof(cluster));
				groom.strandCount = static_cast<uint32_t>(strands.size());
				groom.center = Vector3f{ (lo[0] + hi[0]) * 0.5f, (lo[1] + hi[1]) * 0.5f, (lo[2] + hi[2]) * 0.5f };
				float diagonalSq{ 0.0f };
				for (uint32_t axis{ 0 }; axis < 3; ++axis)
				{
					const float half{ (hi[axis] - lo[axis]) * 0.5f };
					diagonalSq += half * half;
				}
				groom.radius = std::sqrt(diagonalSq) + 0.02f; // 毛の太さぶん余裕
				groom.strength = strength;
				return groom;
			}

			/** タイルを作り、受光点ごとの可視率(髪に遮られずに届く割合)を読み戻す。 */
			/** 既定: タイル 128 テクセル(板 0.32m → 1 テクセル 2.5mm = 毛の間隔 3mm がテクセルに入る。層付き影はこの粒度で使う)。 */
			[[nodiscard]] static HairSunShadowSettings DefaultSettings()
			{
				HairSunShadowSettings settings{};
				settings.tileSize = 128;
				return settings;
			}

			[[nodiscard]] std::vector<float> Run(const std::vector<Groom>& grooms, const Vector3f& sunDirection,
				const std::vector<Query>& queries, const HairSunShadowSettings& settings = DefaultSettings(), HairShadowOutput* outputOut = nullptr)
			{
				const rhi::BufferHandle queryBuffer{ Upload(queries.data(), queries.size() * sizeof(Query)) };
				const uint64_t resultBytes{ static_cast<uint64_t>(queries.size()) * 4 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = resultBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairShadowTestReadback" }) };

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const auto import = [&](const char8_t* name, const rhi::BufferHandle buffer)
					{
						return graph.ImportBuffer(name, buffer, _device->GetBufferDesc(buffer),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					std::vector<HairSunShadowInstance> instances{};
					for (size_t i{ 0 }; i < grooms.size(); ++i)
					{
						HairSunShadowInstance instance{};
						instance.instance = static_cast<uint32_t>(i) + 1;
						instance.points = import(u8"HairShadowTestPoints", grooms[i].points);
						instance.strands = import(u8"HairShadowTestStrands", grooms[i].strands);
						instance.clusters = import(u8"HairShadowTestClusters", grooms[i].clusters);
						instance.strandCount = grooms[i].strandCount;
						instance.maxRadius = kMaxRadius;
						instance.centerWs = grooms[i].center;
						instance.radiusWs = grooms[i].radius;
						instance.strength = grooms[i].strength;
						instances.push_back(instance);
					}
					const HairShadowOutput output{ _pass->AddPass(graph, Span<const HairSunShadowInstance>{ instances.data(), instances.size() },
						sunDirection, settings) };
					if (outputOut != nullptr)
					{
						*outputOut = output;
					}

					const RGBufferHandle queryHandle{ import(u8"HairShadowTestQueries", queryBuffer) };
					rhi::BufferDesc resultDesc{};
					resultDesc.sizeInBytes = resultBytes;
					resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
					resultDesc.memory = rhi::MemoryAccess::GpuOnly;
					const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"HairShadowTestResults", resultDesc) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HairShadowTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct QueryData
					{
						RGBufferReadAccess queries{};
						RGBufferWriteAccess results{};
						RGTextureSRV depth{};
						RGTextureSRV layers{};
					};
					graph.AddComputePass<QueryData>(u8"HairShadowTestQuery",
						[&](ComputePassBuilder& builder, QueryData& data)
						{
							data.queries = builder.Read(queryHandle, rhi::PipelineAccess::SrvCompute);
							data.results = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
							if (output.valid)
							{
								data.depth = builder.Read(graph.CreateSRV(output.depthAtlas), rhi::PipelineAccess::SrvCompute);
								data.layers = builder.Read(graph.CreateSRV(output.layersAtlas), rhi::PipelineAccess::SrvCompute);
							}
						},
						[device = _device.get(), pipeline = _queryPipeline, output, queryCount = static_cast<uint32_t>(queries.size())](
							const RenderGraphRegistry& registry, const QueryData& data, rhi::CommandContext& ctx)
						{
							generated::targets::windows_dx12::gHairShadowTestCB constants{};
							constants.tileCount = output.valid ? output.tileCount : 0u;
							constants.tilesSrv = output.valid ? output.tilesSrv : rhi::InvalidBindlessIndex;
							constants.tilesOffsetBytes = output.tilesOffsetBytes;
							constants.depthAtlasSrv = data.depth.IsValid() ? registry.GetSrvIndex(data.depth) : rhi::InvalidBindlessIndex;
							constants.layersAtlasSrv = data.layers.IsValid() ? registry.GetSrvIndex(data.layers) : rhi::InvalidBindlessIndex;
							constants.queriesSrv = registry.GetSrvIndex(data.queries);
							constants.resultsUav = registry.GetUavIndex(data.results);
							constants.queryCount = queryCount;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((queryCount + 63) / 64, 1, 1);
						});
					struct CopyData
					{
						RGBufferReadAccess results{};
					};
					graph.AddComputePass<CopyData>(u8"HairShadowTestReadbackCopy",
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
				std::vector<float> results(queries.size());
				std::memcpy(results.data(), _device->GetMappedAddress(readback), resultBytes);
				_device->DestroyBuffer(readback);
				return results;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairSunShadowPass> _pass{};
			rhi::PipelineHandle _queryPipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
		};

		/** 水平な毛を y = height に、x 方向へ [-0.1, 0.1]、z を [-0.1, 0.1] に count 本並べる(上から見ると 0.2 × 0.2 の板)。 */
		[[nodiscard]] std::vector<std::vector<HairPackedPoint>> HorizontalSheet(const float height, const uint32_t count)
		{
			std::vector<std::vector<HairPackedPoint>> strands{};
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				const float z{ -0.1f + 0.2f * (static_cast<float>(i) + 0.5f) / static_cast<float>(count) };
				strands.push_back({ MakePoint(-0.1f, height, z, 255), MakePoint(0.0f, height, z, 255), MakePoint(0.1f, height, z, 255) });
			}
			return strands;
		}
	}

	/**
	* 真上からの太陽: 毛の板の下は暗く、板の上と板の外は明るい。本数が多いほど暗い(層の不透明度は 1 − exp(−Σα))。
	* 自分のインスタンスを除外すれば影は掛からない(髪が自分の影を二重に受けない)。影の濃さ 0 のインスタンスは影を作らない。
	*/
	TEST_F(HairSunShadowPassTest, HairShadesWhatIsBelowItAndNotItself)
	{
		const std::vector<Groom> grooms{ UploadGroom(HorizontalSheet(0.0f, 64)) };
		const Vector3f down{ 0.0f, -1.0f, 0.0f };
		const std::vector<Query> queries{
			{ 0.0f, -0.05f, 0.0f, 0xFFFFFFFFu }, // 板の真下
			{ 0.0f, 0.05f, 0.0f, 0xFFFFFFFFu },  // 板の上
			{ 0.5f, -0.05f, 0.0f, 0xFFFFFFFFu }, // 板の外(境界球の外)
			{ 0.0f, -0.05f, 0.0f, 1u },          // 板の真下だが自分のインスタンスを除外
		};
		HairShadowOutput output{};
		const std::vector<float> visibility{ Run(grooms, down, queries, DefaultSettings(), &output) };
		ASSERT_TRUE(output.valid);
		EXPECT_EQ(output.tileCount, 1u);
		EXPECT_LT(visibility[0], 0.5f) << "板の下が暗くない";
		EXPECT_NEAR(visibility[1], 1.0f, 1.0e-3f) << "板の上に影が掛かった";
		EXPECT_NEAR(visibility[2], 1.0f, 1.0e-3f) << "板の外に影が掛かった";
		EXPECT_NEAR(visibility[3], 1.0f, 1.0e-3f) << "自分のインスタンスの影が掛かった";

		// 本数で濃さが増える(16 本 < 64 本 < 256 本)。
		const float sparse{ Run({ UploadGroom(HorizontalSheet(0.0f, 16)) }, down, { queries[0] })[0] };
		const float dense{ Run({ UploadGroom(HorizontalSheet(0.0f, 256)) }, down, { queries[0] })[0] };
		EXPECT_GT(sparse, visibility[0]);
		EXPECT_GT(visibility[0], dense);
		EXPECT_LT(dense, 0.1f);

		// 影の濃さ 0 と 0.5。
		EXPECT_NEAR(Run({ UploadGroom(HorizontalSheet(0.0f, 256), 0.0f) }, down, { queries[0] })[0], 1.0f, 1.0e-3f);
		EXPECT_NEAR(Run({ UploadGroom(HorizontalSheet(0.0f, 256), 0.5f) }, down, { queries[0] })[0], 1.0f - 0.5f * (1.0f - dense), 2.0e-2f);
	}

	/** 層: 2 枚の板(y = 0 と y = −0.05)。板の間の点は上の板の影だけ、下の板の下は両方の影を受ける(層の不透明度が深度で増える)。 */
	TEST_F(HairSunShadowPassTest, LayersAccumulateWithDepth)
	{
		std::vector<std::vector<HairPackedPoint>> twoSheets{ HorizontalSheet(0.0f, 64) };
		const std::vector<std::vector<HairPackedPoint>> lower{ HorizontalSheet(-0.05f, 64) };
		twoSheets.insert(twoSheets.end(), lower.begin(), lower.end());
		const std::vector<Groom> grooms{ UploadGroom(twoSheets) };
		const Vector3f down{ 0.0f, -1.0f, 0.0f };
		const std::vector<Query> queries{
			{ 0.0f, -0.025f, 0.0f, 0xFFFFFFFFu }, // 板の間
			{ 0.0f, -0.1f, 0.0f, 0xFFFFFFFFu },   // 両方の下
		};
		const std::vector<float> visibility{ Run(grooms, down, queries) };
		EXPECT_LT(visibility[0], 0.9f);
		EXPECT_LT(visibility[1], visibility[0]) << "2 枚の下が 1 枚の下より明るい";
	}

	/** 太陽が斜めでも影は光の方向へ落ちる: 板の真下ではなく、光の進行方向へずれた点が暗い。 */
	TEST_F(HairSunShadowPassTest, ShadowFallsAlongTheSunDirection)
	{
		const std::vector<Groom> grooms{ UploadGroom(HorizontalSheet(0.0f, 128)) };
		const float s{ 0.70710678f };
		const Vector3f slanted{ s, -s, 0.0f }; // 45°: +x へ進みながら下へ
		const std::vector<Query> queries{
			{ 0.15f, -0.15f, 0.0f, 0xFFFFFFFFu },  // 板(x ∈ [−0.1, 0.1])から 45° 下へ 0.15 = 影の中
			{ -0.15f, -0.15f, 0.0f, 0xFFFFFFFFu }, // 反対側 = 影の外
		};
		const std::vector<float> visibility{ Run(grooms, slanted, queries) };
		EXPECT_LT(visibility[0], 0.5f);
		EXPECT_NEAR(visibility[1], 1.0f, 1.0e-3f);
	}
}
