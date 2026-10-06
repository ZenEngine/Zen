#include "Hair/HairDensityPass.h"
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
#include <cmath>
#include <cstdint>
#include <cstring>
#include <memory>
#include <vector>

// ZenShaderCompiler 生成のパス定数ミラー。
#include <Passes/HairScatterTest.CsHairScatterQuery.g.h>

// 髪の密度ボリューム(Passes/HairDensity.slang → HairDensityPass)と、受ける側(HairDensityOpticalDepth)・多重散乱(HairDualScattering)の
// GPU 検証(Docs/Design/StrandHair.md §5.2 / §6.2)。
namespace zen::test
{
	namespace
	{
		constexpr float kBoundsMin{ -0.1f };
		constexpr float kBoundsMax{ 0.1f };
		constexpr float kMaxRadius{ 0.004f };
		constexpr uint32_t kResolution{ 64 };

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

		class HairDensityPassTest : public ::testing::Test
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
				_pass = std::make_unique<HairDensityPass>(*_device, *_shaders, *_psoCache);
				rhi::ComputePipelineDesc desc{};
				desc.computeShader = _shaders->GetBytecode("Passes.HairScatterTest", "CsHairScatterQuery");
				desc.debugName = u8"HairScatterQueryPipeline";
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
				for (const rhi::TextureHandle texture : _textures) { _device->DestroyTexture(texture); }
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
					.memory = rhi::MemoryAccess::GpuOnly, .debugName = u8"HairDensityTestBuffer" }) };
				_buffers.push_back(buffer);
				const rhi::BufferHandle staging{ _device->CreateBuffer({ .sizeInBytes = bytes,
					.usage = rhi::BufferUsage::CopySrc, .memory = rhi::MemoryAccess::Upload, .debugName = u8"HairDensityTestStaging" }) };
				std::memcpy(_device->GetMappedAddress(staging), data, bytes);
				rhi::CommandContext* context{ _device->AcquireContext(rhi::CommandQueueType::Graphics) };
				context->CopyBuffer(buffer, 0, staging, 0, bytes);
				context->Barrier(rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::SrvCompute);
				rhi::CommandContext* contexts[]{ context };
				_device->WaitCpu(_device->GetQueue(rhi::CommandQueueType::Graphics).Submit(contexts));
				_device->DestroyBuffer(staging);
				return buffer;
			}

			struct Groom final
			{
				rhi::BufferHandle points{};
				rhi::BufferHandle strands{};
				rhi::BufferHandle clusters{};
				uint32_t strandCount{ 0 };
			};
			[[nodiscard]] Groom UploadGroom(const std::vector<std::vector<HairPackedPoint>>& strandPoints)
			{
				std::vector<HairPackedPoint> points{};
				std::vector<HairStrandGpu> strands{};
				uint32_t segmentCount{ 0 };
				for (size_t i{ 0 }; i < strandPoints.size(); ++i)
				{
					HairStrandGpu strand{};
					strand.pointOffset = static_cast<uint32_t>(points.size());
					strand.segmentOffset = segmentCount;
					strand.packed = HairStrandGpu::Pack(static_cast<uint32_t>(strandPoints[i].size()), 0);
					strand.random = (static_cast<float>(i) + 0.5f) / static_cast<float>(strandPoints.size());
					strands.push_back(strand);
					points.insert(points.end(), strandPoints[i].begin(), strandPoints[i].end());
					segmentCount += static_cast<uint32_t>(strandPoints[i].size()) - 1;
				}
				const HairClusterBoundsGpu cluster{ { kBoundsMin, kBoundsMin, kBoundsMin }, { kBoundsMax, kBoundsMax, kBoundsMax } };
				Groom groom{};
				groom.points = Upload(points.data(), points.size() * sizeof(HairPackedPoint));
				groom.strands = Upload(strands.data(), strands.size() * sizeof(HairStrandGpu));
				groom.clusters = Upload(&cluster, sizeof(cluster));
				groom.strandCount = static_cast<uint32_t>(strands.size());
				return groom;
			}

			/** 問い合わせ(mode 0: 受光点 + 向き / mode 1: 接線・光・視線・(n, scatter, 粗さ)・色)を評価して読み戻す。 */
			[[nodiscard]] std::vector<float> Query(const Groom* groom, const uint32_t mode, const std::vector<float>& queryData,
				const uint32_t queryCount, const uint32_t resultFloats)
			{
				const rhi::BufferHandle queryBuffer{ Upload(queryData.data(), queryData.size() * sizeof(float)) };
				const uint64_t resultBytes{ static_cast<uint64_t>(queryCount) * resultFloats * 4 };
				const rhi::BufferHandle readback{ _device->CreateBuffer({ .sizeInBytes = resultBytes,
					.usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback, .debugName = u8"HairDensityTestReadback" }) };
				rhi::TextureCreateDesc volumeDesc{};
				volumeDesc.width = kResolution;
				volumeDesc.height = kResolution;
				volumeDesc.depthOrArraySize = static_cast<uint16_t>(kResolution);
				volumeDesc.dimension = rhi::TextureDimension::Texture3D;
				volumeDesc.format = rhi::TextureFormat::R16_Float;
				volumeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
				volumeDesc.debugName = u8"HairDensityTestVolume";
				const rhi::TextureHandle volumeTexture{ _device->CreateTexture(volumeDesc) };
				_textures.push_back(volumeTexture);

				_device->BeginFrame();
				{
					RenderGraph graph{ *_device, *_pool };
					const auto import = [&](const char8_t* name, const rhi::BufferHandle buffer)
					{
						return graph.ImportBuffer(name, buffer, _device->GetBufferDesc(buffer),
							rhi::PipelineAccess::SrvCompute, rhi::PipelineAccess::SrvCompute);
					};
					RGTextureHandle volume{};
					if (groom != nullptr)
					{
						volume = graph.ImportTexture(u8"HairDensityTestVolume", volumeTexture, _device->GetTextureDesc(volumeTexture),
							rhi::PipelineAccess::Undefined, rhi::PipelineAccess::SrvCompute);
						HairDensityInputs inputs{};
						inputs.points = import(u8"HairDensityTestPoints", groom->points);
						inputs.strands = import(u8"HairDensityTestStrands", groom->strands);
						inputs.clusters = import(u8"HairDensityTestClusters", groom->clusters);
						inputs.volume = volume;
						inputs.strandCount = groom->strandCount;
						inputs.maxRadius = kMaxRadius;
						for (uint32_t axis{ 0 }; axis < 3; ++axis)
						{
							inputs.boundsMin[axis] = kBoundsMin;
							inputs.boundsMax[axis] = kBoundsMax;
						}
						_pass->AddPass(graph, inputs, kResolution);
					}
					const RGBufferHandle queryHandle{ import(u8"HairDensityTestQueries", queryBuffer) };
					rhi::BufferDesc resultDesc{};
					resultDesc.sizeInBytes = resultBytes;
					resultDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
					resultDesc.memory = rhi::MemoryAccess::GpuOnly;
					const RGBufferHandle resultHandle{ graph.CreateBuffer(u8"HairDensityTestResults", resultDesc) };
					const RGBufferHandle readbackHandle{ graph.ImportBuffer(u8"HairDensityTestReadback", readback,
						rhi::BufferDesc{ .sizeInBytes = resultBytes, .usage = rhi::BufferUsage::CopyDst, .memory = rhi::MemoryAccess::Readback },
						rhi::PipelineAccess::CopyDst, rhi::PipelineAccess::CopyDst) };
					struct QueryData
					{
						RGBufferReadAccess queries{};
						RGBufferWriteAccess results{};
						RGTextureSRV volume{};
					};
					graph.AddComputePass<QueryData>(u8"HairDensityTestQuery",
						[&](ComputePassBuilder& builder, QueryData& data)
						{
							data.queries = builder.Read(queryHandle, rhi::PipelineAccess::SrvCompute);
							data.results = builder.Write(resultHandle, rhi::PipelineAccess::UavCompute);
							if (volume.IsValid())
							{
								data.volume = builder.Read(graph.CreateSRV(volume), rhi::PipelineAccess::SrvCompute);
							}
						},
						[device = _device.get(), pipeline = _queryPipeline, mode, queryCount](
							const RenderGraphRegistry& registry, const QueryData& data, rhi::CommandContext& ctx)
						{
							generated::targets::windows_dx12::gHairScatterTestCB constants{};
							constants.worldToLocal = Matrix44f::Identity;
							constants.boundsMin = Vector3f{ kBoundsMin, kBoundsMin, kBoundsMin };
							constants.boundsMax = Vector3f{ kBoundsMax, kBoundsMax, kBoundsMax };
							constants.volumeSrv = data.volume.IsValid() ? registry.GetSrvIndex(data.volume) : rhi::InvalidBindlessIndex;
							constants.queriesSrv = registry.GetSrvIndex(data.queries);
							constants.resultsUav = registry.GetUavIndex(data.results);
							constants.queryCount = queryCount;
							constants.mode = mode;
							ctx.SetPipeline(pipeline);
							UploadPassConstants(*device, ctx, constants);
							ctx.Dispatch((queryCount + 63) / 64, 1, 1);
						});
					struct CopyData
					{
						RGBufferReadAccess results{};
					};
					graph.AddComputePass<CopyData>(u8"HairDensityTestReadbackCopy",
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
				std::vector<float> results(static_cast<size_t>(queryCount) * resultFloats);
				std::memcpy(results.data(), _device->GetMappedAddress(readback), resultBytes);
				_device->DestroyBuffer(readback);
				return results;
			}

			std::unique_ptr<rhi::Device> _device{};
			std::unique_ptr<RenderGraphResourcePool> _pool{};
			std::unique_ptr<ShaderLibrary> _shaders{};
			std::unique_ptr<PsoCache> _psoCache{};
			std::unique_ptr<HairDensityPass> _pass{};
			rhi::PipelineHandle _queryPipeline{};
			std::vector<rhi::BufferHandle> _buffers{};
			std::vector<rhi::TextureHandle> _textures{};
		};

		/** 水平な毛を y = height に、x 方向へ [-0.08, 0.08]、z を [-0.08, 0.08] に count 本(0.16 × 0.16 の板)。 */
		[[nodiscard]] std::vector<std::vector<HairPackedPoint>> HorizontalSheet(const float height, const uint32_t count)
		{
			std::vector<std::vector<HairPackedPoint>> strands{};
			for (uint32_t i{ 0 }; i < count; ++i)
			{
				const float z{ -0.08f + 0.16f * (static_cast<float>(i) + 0.5f) / static_cast<float>(count) };
				strands.push_back({ MakePoint(-0.08f, height, z, 255), MakePoint(0.0f, height, z, 255), MakePoint(0.08f, height, z, 255) });
			}
			return strands;
		}
	}

	/**
	* 密度 = 単位長さあたりの毛の投影幅の和。板(64 本 × 長さ 0.16 × 直径 8mm = 投影面積 0.082m²)を 0.16 × 0.16 の面に敷くと、
	* 板を縦に貫く光学的厚みの平均は 0.082 / 0.0256 = 3.2(本)。升への量子化で場所により前後するので幅を持たせて見る。
	* 板の上から上へ辿ると 0、境界箱の外からは 0。
	*/
	TEST_F(HairDensityPassTest, OpticalDepthThroughASheetMatchesItsProjectedArea)
	{
		const Groom groom{ UploadGroom(HorizontalSheet(0.0f, 64)) };
		// (受光点, 向き)の組。
		const std::vector<float> queries{
			0.0f, -0.05f, 0.0f, 0.0f,   0.0f, 1.0f, 0.0f, 0.0f,  // 板の下から上へ(板を貫く)
			0.03f, -0.05f, 0.02f, 0.0f, 0.0f, 1.0f, 0.0f, 0.0f, // 別の列
			0.0f, 0.02f, 0.0f, 0.0f,    0.0f, 1.0f, 0.0f, 0.0f,  // 板の上から上へ
			0.0f, -0.05f, 0.0f, 0.0f,   0.0f, -1.0f, 0.0f, 0.0f, // 板の下から下へ(板を通らない)
			0.5f, 0.0f, 0.0f, 0.0f,     0.0f, 1.0f, 0.0f, 0.0f,  // 境界箱の外
		};
		const std::vector<float> depth{ Query(&groom, 0, queries, 5, 1) };
		EXPECT_GT(depth[0], 1.5f);
		EXPECT_LT(depth[0], 6.0f);
		EXPECT_GT(depth[1], 1.5f);
		EXPECT_LT(depth[1], 6.0f);
		EXPECT_NEAR(depth[2], 0.0f, 1.0e-3f);
		EXPECT_NEAR(depth[3], 0.0f, 1.0e-3f);
		EXPECT_NEAR(depth[4], 0.0f, 1.0e-3f);
		// 本数に比例する。
		const Groom denseGroom{ UploadGroom(HorizontalSheet(0.0f, 256)) };
		const float dense{ Query(&denseGroom, 0, queries, 1, 1)[0] };
		EXPECT_NEAR(dense / depth[0], 4.0f, 1.0f);
	}

	/**
	* Dual Scattering: scatter 0 なら本数に依らず単一散乱。手前の本数 0 でも局所の後方散乱(d_b f_back)が足されるので単一散乱以上
	* (ただし同じ桁)。本数が増えると直接光は exp(−n) で減り、暗い髪では全体も単調に減る。明るい髪はピークから外れた向きで
	* 多重散乱が単一散乱を上回る(Zinke らの図のとおり = 散乱が穴を埋める)が、本数に対しては単調に減り、色が暗いほど残らない。
	*/
	TEST_F(HairDensityPassTest, DualScatteringReducesToSingleScatteringWithoutHairInFront)
	{
		// 接線 = +Y、光 = 斜め前上、視線 = 斜め前。
		const float T[3]{ 0.0f, 1.0f, 0.0f };
		const float L[3]{ 0.0f, 0.5f, 0.8660254f };
		const float V[3]{ 0.6f, 0.0f, 0.8f };
		const auto make = [&](const float n, const float scatter, const float roughness, const float r, const float g, const float b)
		{
			return std::vector<float>{ T[0], T[1], T[2], 0.0f, L[0], L[1], L[2], 0.0f, V[0], V[1], V[2], 0.0f,
				n, scatter, roughness, 0.0f, r, g, b, 0.0f };
		};
		const auto query = [&](const std::vector<float>& q) { return Query(nullptr, 1, q, 1, 4); };
		const std::vector<float> single{ query(make(0.0f, 0.0f, 0.4f, 0.8f, 0.6f, 0.4f)) };
		const std::vector<float> noFront{ query(make(0.0f, 1.0f, 0.4f, 0.8f, 0.6f, 0.4f)) };
		const std::vector<float> scatterOff{ query(make(5.0f, 0.0f, 0.4f, 0.8f, 0.6f, 0.4f)) };
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			EXPECT_GT(single[c], 0.0f);
			EXPECT_GE(noFront[c], single[c] * 0.999f) << "c=" << c;
			EXPECT_LT(noFront[c], single[c] * 3.0f) << "本数 0 の局所の後方散乱が単一散乱の桁を超えた(c=" << c << ")";
			EXPECT_NEAR(scatterOff[c], single[c], single[c] * 1.0e-3f) << "c=" << c;
		}
		const std::vector<float> blond5{ query(make(5.0f, 1.0f, 0.4f, 0.8f, 0.6f, 0.4f)) };
		const std::vector<float> blond20{ query(make(20.0f, 1.0f, 0.4f, 0.8f, 0.6f, 0.4f)) };
		const std::vector<float> dark5{ query(make(5.0f, 1.0f, 0.4f, 0.05f, 0.03f, 0.02f)) };
		const std::vector<float> dark0{ query(make(0.0f, 1.0f, 0.4f, 0.05f, 0.03f, 0.02f)) };
		for (uint32_t c{ 0 }; c < 3; ++c)
		{
			EXPECT_GT(blond5[c], 0.0f) << "明るい髪の多重散乱が 0(c=" << c << ")";
			EXPECT_LT(blond5[c], 1.0f) << "値が BSDF の桁を超えた(c=" << c << ")";
			EXPECT_LT(blond20[c], blond5[c]) << "本数が増えて明るくなった(c=" << c << ")";
			EXPECT_LT(dark5[c], dark0[c]) << "暗い髪が奥で暗くならない(c=" << c << ")";
		}
		EXPECT_GT(blond5[0] / noFront[0], dark5[0] / dark0[0]) << "明るい髪の方が奥でも多く残る";
	}
}
