#include "HairProjectPass.h"
#include "HairRasterPass.h" // HairScreenSegment(出力の 1 件)
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairProject.CsHairProject.g.h>

namespace zen
{
	namespace hairprojectgen = generated::targets::windows_dx12;

	HairProjectPass::HairProjectPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.HairProject", "CsHairProject");
		desc.debugName = u8"HairProjectPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	HairProjectPass::~HairProjectPass()
	{
	}

	RGBufferHandle HairProjectPass::AddPass(RenderGraph& graph, const RenderView& view, const HairProjectInputs& inputs)
	{
		rhi::BufferDesc segmentDesc{};
		segmentDesc.sizeInBytes = (std::max)(static_cast<uint64_t>(inputs.segmentCount), uint64_t{ 1 }) * sizeof(HairScreenSegment);
		segmentDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		segmentDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle segments{ graph.CreateBuffer(u8"HairScreenSegments", segmentDesc) };

		hairprojectgen::gHairProjectCB base{};
		base.localToWorld = inputs.localToWorld;
		base.worldToClip = view.GetViewProj();
		base.strandCount = inputs.strandCount;
		base.width = static_cast<float>(view.GetWidth());
		base.height = static_cast<float>(view.GetHeight());
		base.nearDistance = view.GetNearPlane();
		base.maxRadius = inputs.maxRadius;
		base.widthScale = inputs.widthScale;
		base.lodKeep = inputs.lodKeep;
		// 視点距離 1 での「ワールド 1 単位 = 何画素」: NDC の縦は 2 で画面の高さぶん = 射影の縦の倍率 × 高さ / 2。
		base.pixelsPerUnitAtOne = view.GetProjectionScaleY() * static_cast<float>(view.GetHeight()) * 0.5f;

		struct ProjectData
		{
			RGBufferReadAccess points{};
			RGBufferReadAccess strands{};
			RGBufferReadAccess clusters{};
			RGBufferWriteAccess segments{};
		};
		(void)graph.AddComputePass<ProjectData>(u8"Hair.Project",
			[&](ComputePassBuilder& builder, ProjectData& data)
			{
				data.points = builder.Read(inputs.points, rhi::PipelineAccess::SrvCompute);
				data.strands = builder.Read(inputs.strands, rhi::PipelineAccess::SrvCompute);
				data.clusters = builder.Read(inputs.clusters, rhi::PipelineAccess::SrvCompute);
				data.segments = builder.Write(segments, rhi::PipelineAccess::UavCompute);
			},
			[device = &_device, pipeline = _pipeline, base, groups = (inputs.strandCount + 63) / 64](
				const RenderGraphRegistry& registry, const ProjectData& data, rhi::CommandContext& ctx)
			{
				if (groups == 0)
				{
					return;
				}
				hairprojectgen::gHairProjectCB constants{ base };
				constants.pointsSrv = registry.GetSrvIndex(data.points);
				constants.strandsSrv = registry.GetSrvIndex(data.strands);
				constants.clustersSrv = registry.GetSrvIndex(data.clusters);
				constants.segmentsUav = registry.GetUavIndex(data.segments);
				ctx.SetPipeline(pipeline);
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groups, 1, 1);
			});
		return segments;
	}
}
