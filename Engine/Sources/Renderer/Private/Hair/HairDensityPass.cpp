#include "HairDensityPass.h"
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairDensity.CsHairDensityAccumulate.g.h>

namespace zen
{
	namespace hairgen = generated::targets::windows_dx12;

	HairDensityPass::HairDensityPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		const auto makePipeline = [&](const char* entry, const char8_t* name)
		{
			rhi::ComputePipelineDesc desc{};
			desc.computeShader = shaders.GetBytecode("Passes.HairDensity", entry);
			desc.debugName = name;
			return psoCache.GetOrCreate(desc);
		};
		_clearPipeline = makePipeline("CsHairDensityClear", u8"HairDensityClearPipeline");
		_accumulatePipeline = makePipeline("CsHairDensityAccumulate", u8"HairDensityAccumulatePipeline");
		_resolvePipeline = makePipeline("CsHairDensityResolve", u8"HairDensityResolvePipeline");
	}

	HairDensityPass::~HairDensityPass()
	{
	}

	void HairDensityPass::AddPass(RenderGraph& graph, const HairDensityInputs& inputs, const uint32_t resolution)
	{
		if (!IsValid() || inputs.strandCount == 0 || resolution == 0)
		{
			return;
		}
		const uint64_t voxelCount{ static_cast<uint64_t>(resolution) * resolution * resolution };
		rhi::BufferDesc accumulateDesc{};
		accumulateDesc.sizeInBytes = voxelCount * 4;
		accumulateDesc.usage = rhi::BufferUsage::UnorderedAccess;
		accumulateDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle accumulate{ graph.CreateBuffer(u8"HairDensityAccumulate", accumulateDesc) };

		hairgen::gHairDensityCB base{};
		std::memcpy(&base.boundsMin, inputs.boundsMin, sizeof(inputs.boundsMin));
		std::memcpy(&base.boundsMax, inputs.boundsMax, sizeof(inputs.boundsMax));
		base.resolution = resolution;
		base.maxRadius = inputs.maxRadius;
		base.strandCount = inputs.strandCount;
		base.widthScale = inputs.widthScale;

		struct StageData
		{
			RGBufferReadAccess points{};
			RGBufferReadAccess strands{};
			RGBufferReadAccess clusters{};
			RGBufferWriteAccess accumulate{};
			RGTextureUAV volume{};
		};
		enum class Stage : uint8_t { Clear, Accumulate, Resolve };
		const auto addStage = [&](const char8_t* name, const rhi::PipelineHandle pipeline, const Stage stage,
			const uint32_t groupsX, const uint32_t groupsY, const uint32_t groupsZ)
		{
			(void)graph.AddComputePass<StageData>(name,
				[&](ComputePassBuilder& builder, StageData& data)
				{
					data.accumulate = stage == Stage::Clear ? builder.Write(accumulate, rhi::PipelineAccess::UavCompute)
						: builder.ReadWrite(accumulate, rhi::PipelineAccess::UavCompute);
					if (stage == Stage::Accumulate)
					{
						data.points = builder.Read(inputs.points, rhi::PipelineAccess::SrvCompute);
						data.strands = builder.Read(inputs.strands, rhi::PipelineAccess::SrvCompute);
						data.clusters = builder.Read(inputs.clusters, rhi::PipelineAccess::SrvCompute);
					}
					if (stage == Stage::Resolve)
					{
						data.volume = builder.Write(graph.CreateUAV(inputs.volume));
					}
				},
				[device = &_device, pipeline, base, groupsX, groupsY, groupsZ](
					const RenderGraphRegistry& registry, const StageData& data, rhi::CommandContext& ctx)
				{
					hairgen::gHairDensityCB constants{ base };
					constants.pointsSrv = data.points.IsValid() ? registry.GetSrvIndex(data.points) : rhi::InvalidBindlessIndex;
					constants.strandsSrv = data.strands.IsValid() ? registry.GetSrvIndex(data.strands) : rhi::InvalidBindlessIndex;
					constants.clustersSrv = data.clusters.IsValid() ? registry.GetSrvIndex(data.clusters) : rhi::InvalidBindlessIndex;
					constants.accumulateUav = registry.GetUavIndex(data.accumulate);
					constants.volumeUav = data.volume.IsValid() ? registry.GetUavIndex(data.volume) : rhi::InvalidBindlessIndex;
					ctx.SetPipeline(pipeline);
					UploadPassConstants(*device, ctx, constants);
					ctx.Dispatch(groupsX, groupsY, groupsZ);
				});
		};
		addStage(u8"HairDensity.Clear", _clearPipeline, Stage::Clear, static_cast<uint32_t>((voxelCount + 255) / 256), 1, 1);
		addStage(u8"HairDensity.Accumulate", _accumulatePipeline, Stage::Accumulate, (inputs.strandCount + 63) / 64, 1, 1);
		const uint32_t groups{ (resolution + 3) / 4 };
		addStage(u8"HairDensity.Resolve", _resolvePipeline, Stage::Resolve, groups, groups, groups);
	}
}
