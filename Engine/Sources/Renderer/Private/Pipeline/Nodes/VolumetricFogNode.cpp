#include "VolumetricFogNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "ShadowNode.h"
#include "SkyNode.h"

#include "../../Sky/VolumetricFogPass.h"
#include "../../Shadow/CascadedShadowRenderer.h"
#include "../../Shadow/LocalShadowRenderer.h"
#include <Passes/VolumetricFog.CsFogScatter.g.h>

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Math/Vector3.h>
#include <algorithm>
#include <cmath>
#include <cstdint>
#include <cstring>
#include <vector>
#include <ZnRenderer/ViewportHistory.h>

namespace zen
{
	void VolumetricFogNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterSky, 0)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<ShadowMapsProduct>().Requires<SunTransmittanceProduct>()
			.Requires<ClusterGridProduct>().Requires<LightInputsProduct>()
			.Optional<CloudShadowProduct>().Optional<PathTracerStateProduct>()
			.Optional<ProbeBakeProduct>() /* GI プローブボリューム(環境光の in-scatter。VolumetricFog.md) */
			.Modifies<SceneColorProduct>().Produces<FogVolumeProduct>(RenderProductPhase::ViewPrepare);
	}

	VolumetricFogNode::VolumetricFogNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_volumetricFogPass = std::make_unique<VolumetricFogPass>(context.device, context.shaders, context.psoCache);
	}

	VolumetricFogNode::~VolumetricFogNode()
	{

	}

	void VolumetricFogNode::PrepareView(RenderFrame& ctx)
	{
		FogVolumeProduct::Type fogVolume{};

		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };

		if (ctx.scene == nullptr)
		{
			ctx.Write<FogVolumeProduct>(fogVolume);
			return;
		}
		// Volumetric Fog: ビューの永続ボリュームを確保して安定 SRV を得る(水パスが自分の深度でフォグを掛ける)。
		{
			const VolumetricFogFeature& fog{ scene->GetVolumetricFogFeature() };
			if (fog.IsActive() && GCVarVolumetricFog.Get() != 0
				&& view.Settings().IsShown(ShowFlags::VolumetricFog) && !IsOrthographicView(view))
			{
				fogVolume.integratedSrv = _volumetricFogPass->PrepareView(ctx.state, ctx.width, ctx.height);
				fogVolume.maxDistance = fog.Parameters().maxDistance;
			}
		}
		ctx.Write<FogVolumeProduct>(fogVolume);
	}

	void VolumetricFogNode::BuildGraph(RenderFrame& ctx)
	{
		const SunTransmittanceProduct::Type& sunTransmittance{ ctx.Read<SunTransmittanceProduct>() };
		const ShadowMapsProduct::Type& shadowMaps{ ctx.Read<ShadowMapsProduct>() };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const ClusteredLightGrid& clusterGridProduct{ ctx.Read<ClusterGridProduct>() };
		const CloudShadowMapOutput cloudShadowProduct{ OptionalProduct<CloudShadowProduct>(ctx) };
		const FogVolumeProduct::Type fogVolume{ OptionalProduct<FogVolumeProduct>(ctx) };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const ProbeVolumeLightingParams probeParams{ MakeProbeVolumeLightingParams(OptionalProduct<ProbeBakeProduct>(ctx).volume) };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };
		CascadedShadowRenderer* const shadowRenderer{ shadowMaps.csmRenderer };
		LocalShadowRenderer* const localShadowRenderer{ shadowMaps.localRenderer };

		// froxel 型 Volumetric Fog(Docs/Design/VolumetricFog.md)。注入 → 散乱(CSM/雲影/クラスタライト + 時間再投影)→
		// 積分 → 合成。ライティング資源は水パスと同じ LightingPassConstants を b2 のネストで渡す。
		if (pathTracerActive || ctx.scene == nullptr || fogVolume.integratedSrv == rhi::InvalidBindlessIndex)
		{
			return;
		}
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const VolumetricFogFeature& feature{ ctx.scene->GetVolumetricFogFeature() };
		const VolumetricFogParams params{ feature.Parameters() };
		const std::vector<VolumetricFogFeature::Entry>& volumes{ feature.Volumes() };
		const uint32_t gridX{ VolumetricFogPass::GridX(ctx.width) };
		const uint32_t gridY{ VolumetricFogPass::GridY(ctx.height) };
		constexpr uint32_t kSlices{ VolumetricFogPass::kSlices };

		// ---- リソース: material(トランジェント 3D)/ scatter(履歴 = ViewportHistory::fogHistory)/ integrated(永続)----
		rhi::TextureDesc volumeDesc{};
		volumeDesc.width = gridX;
		volumeDesc.height = gridY;
		volumeDesc.depthOrArraySize = static_cast<uint16_t>(kSlices);
		volumeDesc.dimension = rhi::TextureDimension::Texture3D;
		volumeDesc.format = rhi::TextureFormat::R16G16B16A16_Float;
		volumeDesc.usage = rhi::TextureUsage::UnorderedAccess | rhi::TextureUsage::ShaderResource;
		const RGTextureHandle material{ graph.CreateTexture(u8"VolumetricFogMaterial", volumeDesc) };
		const HistoryTextureHandles scatterHistory{ ctx.state.fogHistory.Import(graph, volumeDesc, view.HistoryKey()) };
		constexpr rhi::PipelineAccess kIntegratedSteady{ rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvPixel };
		const rhi::TextureHandle integratedTexture{ _volumetricFogPass->IntegratedTexture(ctx.state) };
		const RGTextureHandle integrated{ graph.ImportTexture(u8"VolumetricFogIntegrated", integratedTexture,
			_device.GetTextureDesc(integratedTexture),
			_volumetricFogPass->IntegratedWritten(ctx.state) ? kIntegratedSteady : rhi::PipelineAccess::Undefined, kIntegratedSteady) };
		_volumetricFogPass->MarkIntegratedWritten(ctx.state);

		// ---- 共通定数(ライティング以外)----
		const auto halton{ [](uint32_t index, const uint32_t base) {
			float result{ 0.0f };
			float f{ 1.0f / static_cast<float>(base) };
			while (index > 0)
			{
				result += f * static_cast<float>(index % base);
				index /= base;
				f /= static_cast<float>(base);
			}
			return result;
		} };
		const uint32_t jitterIndex{ static_cast<uint32_t>(view.FrameIndex() % 16u) + 1u };
		// 定数(2.7KB)は execute ラムダにキャプチャできない(上限あり)ので frame メモリに置いてポインタを渡す。
		// 4 パスは直列実行なので 1 つを共有し、各パスが自分の SRV/UAV index を詰めてから upload する。
		shadergen::gFogCB* const base{ graph.AllocateFrameArray<shadergen::gFogCB>(1).data() };
		*base = shadergen::gFogCB{};
		base->gridX = gridX;
		base->gridY = gridY;
		base->sliceCount = kSlices;
		base->frameIndex = static_cast<uint32_t>(view.FrameIndex());
		base->fogNear = VolumetricFogPass::kFogNearMeters;
		base->fogFar = (std::max)(params.maxDistance, VolumetricFogPass::kFogNearMeters * 4.0f);
		base->cameraNear = view.NearPlane();
		base->invLogFarOverNear = 1.0f / std::log(base->fogFar / base->fogNear);
		base->density = (std::max)(params.density, 0.0f);
		base->heightFalloff = (std::max)(params.heightFalloff, 0.0f);
		base->baseHeight = params.baseHeight;
		base->anisotropy = std::clamp(params.anisotropy, -0.95f, 0.95f);
		base->albedo = Vector3f{ params.albedo[0], params.albedo[1], params.albedo[2] };
		base->ambientScale = params.ambientScale;
		base->sunScale = params.sunScale;
		base->temporalBlend = std::clamp(params.temporalBlend, 0.0f, 0.98f);
		base->jitterX = halton(jitterIndex, 2);
		base->jitterY = halton(jitterIndex, 3);
		base->jitterZ = halton(jitterIndex, 5);
		base->noiseScale = params.noiseScale;
		base->noiseStrength = std::clamp(params.noiseStrength, 0.0f, 1.0f);
		base->windX = params.windX;
		base->windZ = params.windZ;
		base->timeSeconds = view.TimeSeconds();
		base->screenWidth = static_cast<float>(ctx.width);
		base->screenHeight = static_cast<float>(ctx.height);
		base->historyValid = scatterHistory.valid ? 1u : 0u;
		base->debugView = static_cast<uint32_t>((std::max)(GCVarFogDebugView.Get(), 0));
		base->volumeCount = static_cast<uint32_t>((std::min)(volumes.size(), static_cast<size_t>(VolumetricFogFeature::kMaxVolumes)));
		for (uint32_t i = 0; i < base->volumeCount; ++i)
		{
			const FogVolumeDesc& d{ volumes[i].desc };
			std::memcpy(&base->volumes[i].worldToLocal, &d.worldToLocal, sizeof(Matrix44f));
			base->volumes[i].albedo = Vector3f{ d.albedo[0], d.albedo[1], d.albedo[2] };
			base->volumes[i].density = d.density;
			base->volumes[i].halfExtent = Vector3f{ d.halfExtent[0], d.halfExtent[1], d.halfExtent[2] };
			base->volumes[i].falloff = d.falloff;
		}
		const rhi::GpuVirtualAddress viewConstantsVa{ view.ViewConstants() };
		rhi::Device* const device{ &_device };

		// ---- 1. 注入 ----
		struct InjectData final { RGTextureUAV material{}; };
		(void)graph.AddComputePass<InjectData>(u8"VolumetricFogInject",
			[&](ComputePassBuilder& builder, InjectData& data)
			{
				data.material = builder.Write(graph.CreateUAV(material));
			},
			[device, viewConstantsVa, base, pipeline = _volumetricFogPass->InjectPipeline(), gridX, gridY](
				const RenderGraphRegistry& registry, const InjectData& data, rhi::CommandContext& commandContext) mutable
			{
				base->materialUav = registry.GetUavIndex(data.material);
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, *base);
				commandContext.Dispatch((gridX + 7) / 8, (gridY + 7) / 8, kSlices);
			});

		// ---- 2. 散乱 + 時間再投影(遅延/水と同じ影・クラスタ資源を宣言して b2 のネストへ充填)----
		const ShadowOutput& sunShadow{ shadowMaps.sun };
		const LocalShadowOutput& localShadow{ shadowMaps.local };
		const CloudShadowMapOutput cloudShadow{ cloudShadowProduct };
		const ClusteredLightGrid clusterGrid{ clusterGridProduct };
		const PointLightFeature* const pointLights{ lightInputs.pointLights };
		const SpotLightFeature* const spotLights{ lightInputs.spotLights };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };
		const uint32_t skyIrradianceShSrv{ lightInputs.skyIrradianceShSrv };
		const ShadowLightingParams shadowParams{ MakeShadowLightingParams(*shadowRenderer, *localShadowRenderer, 0u) };
		struct ScatterData final
		{
			RGTextureSRV material{};
			RGTextureSRV history{};
			RGTextureUAV scatter{};
			RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
			RGBufferReadAccess shadowFit{};
			RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
			RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
			RGTextureSRV cloudShadow{};
			RGBufferReadAccess clusterLightCount{};
			RGBufferReadAccess clusterLightIndices{};
		};
		(void)graph.AddComputePass<ScatterData>(u8"VolumetricFogScatter",
			[&](ComputePassBuilder& builder, ScatterData& data)
			{
				data.material = builder.Read(graph.CreateSRV(material), rhi::PipelineAccess::SrvCompute);
				if (scatterHistory.valid)
				{
					data.history = builder.Read(graph.CreateSRV(scatterHistory.prev), rhi::PipelineAccess::SrvCompute);
				}
				data.scatter = builder.Write(graph.CreateUAV(scatterHistory.cur));
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					data.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]), rhi::PipelineAccess::SrvCompute);
				}
				if (sunShadow.fitBuffer.IsValid())
				{
					data.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvCompute);
				}
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					data.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]), rhi::PipelineAccess::SrvCompute);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						data.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]), rhi::PipelineAccess::SrvCompute);
					}
				}
				if (cloudShadow.valid)
				{
					data.cloudShadow = builder.Read(graph.CreateSRV(cloudShadow.map), rhi::PipelineAccess::SrvCompute);
				}
				if (clusterGrid.valid)
				{
					data.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvCompute);
					data.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvCompute);
				}
			},
			[device, viewConstantsVa, base, pipeline = _volumetricFogPass->ScatterPipeline(), gridX, gridY,
				pointLights, spotLights, directionalLights, cloudShadow, sunShadow, localShadow, shadowParams, clusterGrid,
				sunTransmittance = sunTransmittance.camera, skyIrradianceShSrv, probeParams](
				const RenderGraphRegistry& registry, const ScatterData& data, rhi::CommandContext& commandContext) mutable
			{
				shadergen::gLightingConstantsCB lighting{};
				lighting.baseColorIndex = rhi::InvalidBindlessIndex;
				lighting.normalIndex = rhi::InvalidBindlessIndex;
				lighting.rmIndex = rhi::InvalidBindlessIndex;
				lighting.depthIndex = rhi::InvalidBindlessIndex;
				lighting.ssaoIndex = rhi::InvalidBindlessIndex;
				lighting.gbufferEmissiveIndex = rhi::InvalidBindlessIndex; // G-Buffer3 を読まないパス(GBufferEmissiveAoUnlit.md)
				lighting.sssDiffuseUavIndex = rhi::InvalidBindlessIndex;
				lighting.sssProfileBufferIndex = rhi::InvalidBindlessIndex; // プロファイルの表なし = パス定数の既定
				lighting.hairShadowTileCount = 0u; // 髪の影は非対象(StrandHair.md §6.4)
				lighting.hairShadowTilesIndex = rhi::InvalidBindlessIndex;
				lighting.hairShadowDepthIndex = rhi::InvalidBindlessIndex;
				lighting.hairShadowLayersIndex = rhi::InvalidBindlessIndex;
				lighting.skyIrradianceShIndex = skyIrradianceShSrv;
				lighting.prefilteredEnvIndex = rhi::InvalidBindlessIndex;
				lighting.envBrdfLutIndex = rhi::InvalidBindlessIndex;
				lighting.reflectionProbeBufferIndex = rhi::InvalidBindlessIndex;
				lighting.clusterProbeCountIndex = rhi::InvalidBindlessIndex;
				lighting.clusterProbeIndicesIndex = rhi::InvalidBindlessIndex;
				lighting.ssrReflectionIndex = rhi::InvalidBindlessIndex;
				FillProbeVolumeLightingConstants(lighting, probeParams); // 無効 = 未ベイク(空 SH のまま)
				lighting.directionalLightBufferIndex = directionalLights != nullptr ? directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				lighting.directionalLightCount = directionalLights != nullptr ? directionalLights->LightCount() : 0u;
				lighting.sunTransmittance = sunTransmittance;
				lighting.pointLightBufferIndex = pointLights != nullptr ? pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				lighting.pointLightCount = pointLights != nullptr ? pointLights->LightCount() : 0u;
				lighting.spotLightBufferIndex = spotLights != nullptr ? spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				lighting.spotLightCount = spotLights != nullptr ? spotLights->LightCount() : 0u;
				lighting.cloudShadowMapIndex = rhi::InvalidBindlessIndex;
				if (cloudShadow.valid && data.cloudShadow.IsValid())
				{
					lighting.cloudShadowMapIndex = registry.GetSrvIndex(data.cloudShadow);
					lighting.cloudShadowCenterWs = cloudShadow.centerWs;
					lighting.cloudShadowAxisU = cloudShadow.axisU;
					lighting.cloudShadowAxisV = cloudShadow.axisV;
					lighting.cloudShadowInvExtentWs = 1.0f / (std::max)(cloudShadow.extentWs, 1.0e-3f);
				}
				if (clusterGrid.valid)
				{
					lighting.useClusters = 1u;
					lighting.clusterLightCountIndex = registry.GetSrvIndex(data.clusterLightCount);
					lighting.clusterLightIndicesIndex = registry.GetSrvIndex(data.clusterLightIndices);
					lighting.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
					lighting.clusterGridX = clusterGrid.gridX;
					lighting.clusterGridY = clusterGrid.gridY;
					lighting.clusterGridZ = clusterGrid.gridZ;
					lighting.clusterTileSizePx = clusterGrid.tileSizePx;
					lighting.clusterScreenWidth = clusterGrid.screenWidth;
					lighting.clusterScreenHeight = clusterGrid.screenHeight;
					lighting.clusterZNear = clusterGrid.zNear;
					lighting.clusterZFar = clusterGrid.zFar;
				}
				ShadowLightingSrvs shadowSrvs{};
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					shadowSrvs.cascades[i] = registry.GetSrvIndex(data.shadowMaps[i]);
				}
				shadowSrvs.fit = data.shadowFit.IsValid() ? registry.GetSrvIndex(data.shadowFit) : rhi::InvalidBindlessIndex;
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					shadowSrvs.spots[i] = registry.GetSrvIndex(data.spotShadowMaps[i]);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						shadowSrvs.points[i] = registry.GetSrvIndex(data.pointShadowMaps[i]);
					}
				}
				FillShadowLightingConstants(lighting, sunShadow, localShadow, shadowSrvs, shadowParams);
				static_assert(sizeof(base->lighting) == sizeof(lighting), "LightingPassConstants のネストと遅延ミラーのレイアウトが一致すること");
				std::memcpy(&base->lighting, &lighting, sizeof(lighting));
				base->materialSrv = registry.GetSrvIndex(data.material);
				base->historySrv = data.history.IsValid() ? registry.GetSrvIndex(data.history) : rhi::InvalidBindlessIndex;
				base->scatterUav = registry.GetUavIndex(data.scatter);
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, *base);
				commandContext.Dispatch((gridX + 7) / 8, (gridY + 7) / 8, kSlices);
			});

		// ---- 3. 積分 ----
		struct IntegrateData final
		{
			RGTextureSRV scatter{};
			RGTextureUAV integrated{};
		};
		(void)graph.AddComputePass<IntegrateData>(u8"VolumetricFogIntegrate",
			[&](ComputePassBuilder& builder, IntegrateData& data)
			{
				data.scatter = builder.Read(graph.CreateSRV(scatterHistory.cur), rhi::PipelineAccess::SrvCompute);
				data.integrated = builder.Write(graph.CreateUAV(integrated));
			},
			[device, viewConstantsVa, base, pipeline = _volumetricFogPass->IntegratePipeline(), gridX, gridY](
				const RenderGraphRegistry& registry, const IntegrateData& data, rhi::CommandContext& commandContext) mutable
			{
				base->scatterSrv = registry.GetSrvIndex(data.scatter);
				base->integratedUav = registry.GetUavIndex(data.integrated);
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, *base);
				commandContext.Dispatch((gridX + 7) / 8, (gridY + 7) / 8, 1);
			});

		// ---- 4. 合成(不透明/スカイ。水/半透明は各自の深度で FogIntegrated を読む)----
		struct CompositeData final
		{
			RGTextureSRV integrated{};
			RGTextureSRV material{};
			RGTextureSRV depth{};
			RGTextureHandle output{};
		};
		const CompositeData& composite{ graph.AddRasterPass<CompositeData>(u8"VolumetricFogComposite",
			[&](RasterPassBuilder& builder, CompositeData& data)
			{
				data.integrated = builder.Read(graph.CreateSRV(integrated), rhi::PipelineAccess::SrvPixel);
				data.material = builder.Read(graph.CreateSRV(material), rhi::PipelineAccess::SrvPixel);
				data.depth = builder.Read(graph.CreateSRV(sceneDepthIn), rhi::PipelineAccess::SrvPixel);
				data.output = builder.UseColorTarget(graph.CreateRTV(sceneColorIn), rhi::RenderTargetAction::Load_Store);
			},
			[device, viewConstantsVa, base, pipeline = _volumetricFogPass->CompositePipeline()](
				const RenderGraphRegistry& registry, const CompositeData& data, rhi::CommandContext& commandContext) mutable
			{
				base->integratedSrv = registry.GetSrvIndex(data.integrated);
				base->materialSrv = registry.GetSrvIndex(data.material);
				base->depthSrv = registry.GetSrvIndex(data.depth);
				commandContext.SetPipeline(pipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa);
				UploadPassConstants(*device, commandContext, *base);
				commandContext.Draw(3, 1, 0, 0);
			}) };
		ctx.Write<SceneColorProduct>(composite.output);
	}

}
