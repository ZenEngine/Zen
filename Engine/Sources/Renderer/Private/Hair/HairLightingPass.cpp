#include "HairLightingPass.h"
#include "../Translucency/TranslucentPass.h" // TranslucentLightingInputs / 照明資源の宣言と定数の充填(半透明・粒の照明と共有)
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderer/PsoCache.h>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/ShaderConstantSlot.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <algorithm>
#include <cstring>

// ZenShaderCompiler 生成のパス定数ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/HairLighting.CsHairLighting.g.h>
#include <Passes/DeferredLighting.PsDeferredLighting.g.h> // gLightingConstantsCB(照明定数の充填先)

namespace zen
{
	namespace hairlightgen = generated::targets::windows_dx12;

	HairLightingPass::HairLightingPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache)
		: _device{ device }
	{
		rhi::ComputePipelineDesc desc{};
		desc.computeShader = shaders.GetBytecode("Passes.HairLighting", "CsHairLighting");
		desc.debugName = u8"HairLightingPipeline";
		_pipeline = psoCache.GetOrCreate(desc);
	}

	HairLightingPass::~HairLightingPass()
	{
	}

	RGBufferHandle HairLightingPass::AddPass(RenderGraph& graph, const RenderView& view, const HairProjectInputs& groom,
		const TranslucentLightingInputs& lighting, const HairShadingParams& shading, const uint32_t instance)
	{
		rhi::BufferDesc colorDesc{};
		colorDesc.sizeInBytes = (std::max)(static_cast<uint64_t>(groom.pointCount), uint64_t{ 1 }) * 16;
		colorDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource;
		colorDesc.memory = rhi::MemoryAccess::GpuOnly;
		const RGBufferHandle colors{ graph.CreateBuffer(u8"HairVertexColors", colorDesc) };

		// 実行時のラムダへ渡す値(定数バッファ全体は照明のネストで 1KB を超えるので、ラムダの中で組み立てる)。
		struct Params final
		{
			Matrix44f localToWorld{ Matrix44f::Identity };
			Matrix44f worldToClip{ Matrix44f::Identity };
			Vector3f cameraWorldPos{ 0.0f, 0.0f, 0.0f };
			uint32_t strandCount{ 0 };
			HairShadingParams shading{};
			float width{ 0.0f };
			float height{ 0.0f };
			uint32_t instance{ 0xFFFFFFFFu };
			Matrix44f worldToLocal{ Matrix44f::Identity };
			float boundsMin[3]{};
			float boundsMax[3]{};
			float selfShadowOpacity{ 0.6f };
		};
		Params params{};
		params.instance = instance;
		params.worldToLocal = groom.localToWorld.InverseFast();
		std::memcpy(params.boundsMin, groom.boundsMin, sizeof(params.boundsMin));
		std::memcpy(params.boundsMax, groom.boundsMax, sizeof(params.boundsMax));
		params.selfShadowOpacity = groom.selfShadowOpacity;
		params.localToWorld = groom.localToWorld;
		params.worldToClip = view.GetViewProj();
		params.cameraWorldPos = view.GetCameraPosition();
		params.strandCount = groom.strandCount;
		params.shading = shading;
		params.width = static_cast<float>(view.GetWidth());
		params.height = static_cast<float>(view.GetHeight());

		struct LightingData
		{
			RGBufferReadAccess points{};
			RGBufferReadAccess strands{};
			RGBufferReadAccess clusters{};
			RGBufferWriteAccess colors{};
			RGTextureSRV density{};
			TranslucentLightingReads lighting{};
		};
		(void)graph.AddComputePass<LightingData>(u8"Hair.Lighting",
			[&](ComputePassBuilder& builder, LightingData& data)
			{
				data.points = builder.Read(groom.points, rhi::PipelineAccess::SrvCompute);
				data.strands = builder.Read(groom.strands, rhi::PipelineAccess::SrvCompute);
				data.clusters = builder.Read(groom.clusters, rhi::PipelineAccess::SrvCompute);
				data.colors = builder.Write(colors, rhi::PipelineAccess::UavCompute);
				if (groom.density.IsValid())
				{
					data.density = builder.Read(graph.CreateSRV(groom.density), rhi::PipelineAccess::SrvCompute);
				}
				DeclareTranslucentLightingReads(builder, graph, lighting, rhi::PipelineAccess::SrvCompute, data.lighting);
			},
			[device = &_device, pipeline = _pipeline, params, lighting, viewConstantsVa = view.GetViewConstants(),
				groups = (groom.strandCount + 63) / 64](
				const RenderGraphRegistry& registry, const LightingData& data, rhi::CommandContext& ctx)
			{
				if (groups == 0)
				{
					return;
				}
				hairlightgen::gHairLightingCB constants{};
				constants.localToWorld = params.localToWorld;
				constants.worldToClip = params.worldToClip;
				constants.cameraWorldPos = params.cameraWorldPos;
				constants.strandCount = params.strandCount;
				constants.baseColor = params.shading.baseColor;
				constants.roughness = params.shading.roughness;
				constants.specularScale = params.shading.specularScale;
				constants.width = params.width;
				constants.height = params.height;
				constants.instance = params.instance;
				constants.worldToLocal = params.worldToLocal;
				std::memcpy(&constants.densityBoundsMin, params.boundsMin, sizeof(params.boundsMin));
				std::memcpy(&constants.densityBoundsMax, params.boundsMax, sizeof(params.boundsMax));
				constants.scatter = params.shading.scatter;
				constants.selfShadowOpacity = params.selfShadowOpacity;
				constants.densitySrv = data.density.IsValid() ? registry.GetSrvIndex(data.density) : rhi::InvalidBindlessIndex;
				// 照明(b2 のネスト。遅延 / 水 / 霧 / 半透明 / 粒と同じ充填)。
				hairlightgen::gLightingConstantsCB light{};
				FillTranslucentLightingConstants(light, lighting, data.lighting, registry);
				static_assert(sizeof(constants.lighting) == sizeof(light), "LightingPassConstants のネストと遅延ミラーのレイアウトが一致すること");
				std::memcpy(&constants.lighting, &light, sizeof(light));
				constants.pointsSrv = registry.GetSrvIndex(data.points);
				constants.strandsSrv = registry.GetSrvIndex(data.strands);
				constants.clustersSrv = registry.GetSrvIndex(data.clusters);
				constants.colorsUav = registry.GetUavIndex(data.colors);
				ctx.SetPipeline(pipeline);
				SetShaderConstants(ctx, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView
				UploadPassConstants(*device, ctx, constants);
				ctx.Dispatch(groups, 1, 1);
			});
		return colors;
	}
}
