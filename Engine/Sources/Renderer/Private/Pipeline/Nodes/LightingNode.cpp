#include "LightingNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "ShadowNode.h"
#include "RayTracingNode.h"
#include "SkyNode.h"
#include "SubsurfaceNode.h"
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include "LightingNode.h"

#include "../../Lighting/ClusteredLightCulling.h"
#include "../../Lighting/SubsurfaceScatteringPass.h"
#include "../../Shadow/CascadedShadowRenderer.h"
#include "../../Shadow/LocalShadowRenderer.h"
#include "../../RayTracing/GiProbeVolume.h"
#include "../../Sky/VolumetricCloudsPass.h"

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
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <algorithm>
#include <cstdint>
#include <ZnRenderer/ShaderLibrary.h>
#include <ZnRenderer/PsoCache.h>

namespace zen
{
	void LightingNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeLighting, 50)
			.Requires<GBufferProduct>().Requires<ShadowMapsProduct>().Requires<LightInputsProduct>()
			.Requires<SunTransmittanceProduct>().Requires<ProbeBakeProduct>()
			.Optional<SsaoProduct>().Optional<SsrProduct>().Optional<ReflectionsProduct>().Optional<CloudShadowProduct>().Optional<HairShadowMapsProduct>()
			.Produces<SceneColorProduct>().Produces<SceneDepthProduct>().Produces<SssDiffuseProduct>().Produces<ClusterGridProduct>();
	}

	LightingNode::LightingNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		{
			// フルスクリーンのライティング PSO。深度テスト無し・単一カラー(HDR シーンカラーと同形式)。
			rhi::GraphicsPipelineDesc desc{};
			desc.vertexShader = context.shaders.GetBytecode("Passes.DeferredLighting", "VsDeferredLighting");
			desc.pixelShader = context.shaders.GetBytecode("Passes.DeferredLighting", "PsDeferredLighting");
			desc.topology = rhi::PrimitiveTopology::TriangleList;
			desc.raster.cullMode = rhi::CullMode::None;
			desc.depthStencil.depthTestEnable = false;
			desc.depthStencil.depthWriteEnable = false;
			desc.numColorTargets = 1;
			desc.colorFormats[0] = rhi::TextureFormat::R16G16B16A16_Float;
			desc.depthFormat = rhi::TextureFormat::Undefined;
			desc.debugName = u8"DeferredLightingPipeline";
			_lightingPipeline = context.psoCache.GetOrCreate(desc);
		}
		_clusteredLightCulling = std::make_unique<ClusteredLightCulling>(context.device, context.shaders, context.psoCache);
	}

	LightingNode::~LightingNode()
	{

	}

	void LightingNode::BuildGraph(RenderFrame& ctx)
	{
		const SunTransmittanceProduct::Type& sunTransmittance{ ctx.Read<SunTransmittanceProduct>() };
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		const ShadowMapsProduct::Type& shadowMaps{ ctx.Read<ShadowMapsProduct>() };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const CloudShadowMapOutput cloudShadowProduct{ OptionalProduct<CloudShadowProduct>(ctx) };
		const HairShadowOutput hairShadow{ OptionalProduct<HairShadowMapsProduct>(ctx).shadow };
		GiProbeVolume* const probeVolume{ OptionalProduct<ProbeBakeProduct>(ctx).volume };
		CascadedShadowRenderer* const shadowRenderer{ shadowMaps.csmRenderer };
		LocalShadowRenderer* const localShadowRenderer{ shadowMaps.localRenderer };

		SubsurfaceScatteringPass* const subsurfacePass{ ctx.pipeline.FindNode<SubsurfaceNode>() != nullptr ? &ctx.pipeline.FindNode<SubsurfaceNode>()->Pass() : nullptr };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const RGTextureHandle viewportColor{ ctx.viewportColor };
		const GBufferOutput& gbuffer{ gbufferProduct.textures };
		const RGTextureHandle ssaoTerm{ OptionalProduct<SsaoProduct>(ctx) };
		const ShadowOutput& sunShadow{ shadowMaps.sun };
		const LocalShadowOutput& localShadow{ shadowMaps.local };
		const FarShadowOutput& farShadow{ shadowMaps.farShadow };
		const CloudShadowMapOutput cloudShadow{ cloudShadowProduct };
		const PointLightFeature* const pointLights{ lightInputs.pointLights };
		const SpotLightFeature* const spotLights{ lightInputs.spotLights };
		const DirectionalLightFeature* const directionalLights{ lightInputs.directionalLights };
		const uint32_t skyIrradianceShSrv{ lightInputs.skyIrradianceShSrv };
		const uint32_t prefilteredEnvSrv{ lightInputs.prefilteredEnvSrv };
		const uint32_t reflectionProbeBufferSrv{ lightInputs.reflectionProbeBufferSrv };
		const uint32_t reflectionProbeCount{ lightInputs.reflectionProbeCount };
		// 反射の層: r.Reflections の経路(ReflectionsNode)があればそれを、無ければ従来 SSR を読む(同じ契約・同じ合成)。
		const RGTextureHandle reflectionsTerm{ OptionalProduct<ReflectionsProduct>(ctx) };
		const RGTextureHandle ssrTerm{ reflectionsTerm.IsValid() ? reflectionsTerm : OptionalProduct<SsrProduct>(ctx) };
		// 環境 BRDF の LUT(split-sum)。LightInputs は空かプローブがあるときだけ渡す(どちらも無ければ鏡面の環境光は 0)。
		// 反射の層(SSR / RT)は空やプローブが無くても映すべき光を持つので、そのときも LUT を渡す
		// (渡さないと鏡面の環境光ごと 0 になり、反射の層が黙って捨てられる)。LUT は焼いたフレームの終端まで UAV なので、
		// 焼いたフレームより後だけ渡す(LUT は bindless 直読みで、グラフの依存を宣言していない。同じグラフの他の view も同じ)。
		const bool reflectionLayerNeedsLut{ lightInputs.envBrdfLutSrv == rhi::InvalidBindlessIndex && ssrTerm.IsValid()
			&& lightInputs.skyLight != nullptr && lightInputs.skyLight->IsEnvBrdfLutReadyForSampling(ctx.frameIndex) };
		const uint32_t envBrdfLutSrv{ reflectionLayerNeedsLut ? lightInputs.skyLight->EnvBrdfLutSrv() : lightInputs.envBrdfLutSrv };
		const rhi::PipelineHandle lightingPipeline{ _lightingPipeline };
		const rhi::GpuVirtualAddress viewConstantsVa{ view.ViewConstants() };

		// ---- 肌 SSS(r.SSS): ライティング PS が拡散放射照度を分離して書く UAV。正射影ビューは SSS パス側の
		//      半径→画素変換(透視前提)が成り立たないので分離しない(肌も通常ライティング)。 ----
		// 肌のマテリアルが 1 つも結線されていないシーンでは拡散を分離しない(分離バッファと SSS パスの全画面コストを払わない。
		// SubsurfaceScattering.md §8.2)。scene 無し(単体のパイプラインテスト等)は従来どおり CVar だけで決める。
		const bool sceneHasSubsurface{ scene == nullptr || scene->GetSubsurfaceProfiles().Table().HasSubsurfaceMaterials() };
		const bool sssEnabled{ subsurfacePass != nullptr && GCVarSss.Get() != 0 && !IsOrthographicView(view) && sceneHasSubsurface };
		const RGTextureHandle sssDiffuse{ sssEnabled
			? SubsurfaceScatteringPass::CreateDiffuseTexture(graph, ctx.width, ctx.height) : RGTextureHandle{} };
		const SubsurfaceProfile sssProfile{ SubsurfaceScatteringPass::CurrentProfile() };
		// 厚みのタップ数は品質段だけで決まる(方式の選択には依らない)。環境光の透過の強さは CVar。
		const uint32_t sssThicknessTaps{ SubsurfaceScatteringPass::CurrentBlurSettings(true).thicknessTaps };
		const float sssAmbientTransmission{ SubsurfaceScatteringPass::CurrentAmbientTransmission() };
		// プロファイルの表(シーンごと。CollectNode::PrepareScene が転送済み)。シーン無し・未転送 = 無効 = パス定数の既定で描く。
		const uint32_t sssProfileBufferSrv{ scene != nullptr
			? scene->GetSubsurfaceProfiles().SrvIndex() : rhi::InvalidBindlessIndex };

		// ---- Clustered Deferred: froxel を構築しポイントライトをカリング(r.Lighting.Clustered)。
		//      scene 有り & ポイントライト有り & CVar ON のみ。無効時はライティングがブルートへフォールバック。 ----
		// 正射影ビューは froxel(原点からのレイで Z 平面と交差)と near÷depth のスライス索引が成り立たない
		// = ブルートへ落とす(ライト数が少ないエディタ従ビューなのでコストは問題にならない)。
		ClusteredLightGrid clusterGrid{};
		if (scene != nullptr && GCVarClusteredLighting.Get() != 0 && !IsOrthographicView(view))
		{
			clusterGrid = _clusteredLightCulling->AddPasses(graph, view, *scene);
		}
		ctx.Write<ClusterGridProduct>(clusterGrid); // 水パスも同じ froxel リストでローカルライトを引く

		// ---- 適応プローブボリューム GI(gi.bakevolume): 完了時のみライティングへ供給(ベイク中は空 SH のまま)。 ----
		const ProbeVolumeLightingParams probeParams{ MakeProbeVolumeLightingParams(probeVolume) };

		struct LightingPassData
		{
			RGTextureSRV baseColor{};
			RGTextureSRV normal{};
			RGTextureSRV rm{};
			RGTextureSRV emissive{};                  // G-Buffer3(エミッシブ + マテリアル AO。無効 = 古い G-Buffer の作り手)
			RGTextureSRV depth{};
			RGTextureSRV ssao{};
			RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
			RGTextureSRV farShadowMap{};
			RGBufferReadAccess shadowFit{}; // 真 SDSM: カスケード行列/texel/分割のフィットバッファ(PS 読み)
			RGBufferReadAccess clusterProbeCount{};   // 反射プローブのクラスタ割り当て(probesValid 時のみ)
			RGBufferReadAccess clusterProbeIndices{};
			RGTextureSRV ssr{};                       // SSR term(rgb=放射輝度, a=信頼度。無効 = Off)
			RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
			RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
			RGTextureSRV cloudShadow{};                // 雲影マップ(valid 時のみ)
			RGTextureSRV hairShadowDepth{};            // 髪の太陽の影(valid 時のみ)
			RGTextureSRV hairShadowLayers{};
			RGTextureUAV sssDiffuse{};                 // 肌の拡散放射照度(r.SSS 有効時のみ。PS から UAV 書き)
			RGTextureHandle output{};
			RGBufferReadAccess clusterLightCount{};   // Clustered: per-cluster ライト件数(valid 時のみ Read)
			RGBufferReadAccess clusterLightIndices{}; // Clustered: per-cluster ライトインデックス
		};
		ShadowLightingParams shadowParams{ MakeShadowLightingParams(*shadowRenderer, *localShadowRenderer,
			GCVarShadowVisualize.Get() != 0 ? 1u : 0u) };
		ApplyFarShadowLightingParams(shadowParams, farShadow); // 遠景影(地形カスケード)
		// ライティング内訳ビュー(ViewMode 30-33)。**per-view** の設定が真実なので、4 分割の各ペインが
		// 別々の内訳を出せる(グローバル CVar にしない)。Off なら定数 0 = 従来どおりのライティング。
		const uint32_t debugLightingMode{ static_cast<uint32_t>(
			DebugLightingModeFromViewMode(view.Settings().viewMode)) };
		const bool injectNaN{ GCVarDebugInjectNaN.Get() != 0 }; // 検査の自己検証(画面中央 1 画素の NaN)
		const LightingPassData& lighting{ graph.AddRasterPass<LightingPassData>(
			u8"Passes.DeferredLighting",
			[&](RasterPassBuilder& builder, LightingPassData& passData)
			{
				passData.baseColor = builder.Read(graph.CreateSRV(gbuffer.baseColor));
				passData.normal = builder.Read(graph.CreateSRV(gbuffer.normal));
				passData.rm = builder.Read(graph.CreateSRV(gbuffer.rm));
				if (gbuffer.emissive.IsValid())
				{
					passData.emissive = builder.Read(graph.CreateSRV(gbuffer.emissive));
				}
				passData.depth = builder.Read(graph.CreateSRV(gbuffer.depth));
				if (ssaoTerm.IsValid()) // SSAO Off 時は無効=読まない(下で ssaoIndex を無効に)
				{
					passData.ssao = builder.Read(graph.CreateSRV(ssaoTerm));
				}
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					passData.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]));
				}
				if (sunShadow.fitBuffer.IsValid()) // 真 SDSM: 行列/texel/分割はフィットバッファが真実
				{
					passData.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (farShadow.valid) // 遠景影(地形カスケード)
				{
					passData.farShadowMap = builder.Read(graph.CreateSRV(farShadow.map));
				}
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					passData.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]));
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						passData.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]));
					}
				}
				if (clusterGrid.valid)
				{
					passData.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.probesValid)
				{
					passData.clusterProbeCount = builder.Read(clusterGrid.probeCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterProbeIndices = builder.Read(clusterGrid.probeIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				if (ssrTerm.IsValid())
				{
					passData.ssr = builder.Read(graph.CreateSRV(ssrTerm), rhi::PipelineAccess::SrvPixel);
				}
				if (hairShadow.valid)
				{
					passData.hairShadowDepth = builder.Read(graph.CreateSRV(hairShadow.depthAtlas));
					passData.hairShadowLayers = builder.Read(graph.CreateSRV(hairShadow.layersAtlas));
				}
				if (cloudShadow.valid)
				{
					passData.cloudShadow = builder.Read(graph.CreateSRV(cloudShadow.map));
				}
				if (sssDiffuse.IsValid())
				{
					passData.sssDiffuse = builder.Write(graph.CreateUAV(sssDiffuse), rhi::PipelineAccess::UavGraphics);
				}
				passData.output = builder.UseColorTarget(graph.CreateRTV(viewportColor), rhi::RenderTargetAction::Clear_Store);
			},
			[device = &_device, lightingPipeline, pointLights, spotLights, directionalLights, viewConstantsVa, cloudShadow, hairShadow, sunTransmittance = sunTransmittance.camera,
				skyIrradianceShSrv, prefilteredEnvSrv, envBrdfLutSrv, reflectionProbeBufferSrv, reflectionProbeCount,
				probeParams, sunShadow, localShadow, shadowParams, clusterGrid, sssProfile, sssProfileBufferSrv, sssThicknessTaps, sssAmbientTransmission, debugLightingMode, injectNaN](
				const RenderGraphRegistry& registry, const LightingPassData& passData, rhi::CommandContext& commandContext)
			{
				// パス定数(b2)。DeferredLighting.slang の LightingPassConstants の生成ミラー。
				shadergen::gLightingConstantsCB constants{};
				constants.baseColorIndex = registry.GetSrvIndex(passData.baseColor);
				constants.debugLightingMode = debugLightingMode; // ViewMode 30-33(0 = 通常)
				constants.debugInjectNaN = injectNaN ? 1u : 0u;   // 検査の自己検証(r.Debug.InjectNaN)
				// 肌 SSS: 無効 index = 分離なし(ゼロ初期化は有効 index 0 なので必ず明示する)。
				constants.sssDiffuseUavIndex = passData.sssDiffuse.IsValid()
					? registry.GetUavIndex(passData.sssDiffuse) : rhi::InvalidBindlessIndex;
				constants.sssProfileBufferIndex = sssProfileBufferSrv;
				constants.sssThicknessTaps = sssThicknessTaps;
				constants.sssAmbientTransmission = sssAmbientTransmission;
				constants.sssTransmissionScale = sssProfile.transmissionScale;
				constants.sssThicknessScaleWs = sssProfile.thicknessScaleWs;
				constants.sssDiffusionDistanceWs = sssProfile.diffusionDistanceWs;
				constants.sssSpecularLobe = sssProfile.specularLobe;
				constants.sssShadowThicknessScale = sssProfile.shadowThicknessScale;
				constants.normalIndex = registry.GetSrvIndex(passData.normal);
				constants.rmIndex = registry.GetSrvIndex(passData.rm);
				constants.gbufferEmissiveIndex = passData.emissive.IsValid()
					? registry.GetSrvIndex(passData.emissive) : rhi::InvalidBindlessIndex;
				constants.depthIndex = registry.GetSrvIndex(passData.depth);
				constants.ssaoIndex = passData.ssao.IsValid() ? registry.GetSrvIndex(passData.ssao) : rhi::InvalidBindlessIndex;
				constants.directionalLightBufferIndex = directionalLights != nullptr ? directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.directionalLightCount = directionalLights != nullptr ? directionalLights->LightCount() : 0u;
				constants.sunTransmittance = sunTransmittance;
				constants.pointLightBufferIndex = pointLights != nullptr ? pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.pointLightCount = pointLights != nullptr ? pointLights->LightCount() : 0u;
				constants.spotLightBufferIndex = spotLights != nullptr ? spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				constants.spotLightCount = spotLights != nullptr ? spotLights->LightCount() : 0u;
				constants.skyIrradianceShIndex = skyIrradianceShSrv;
				constants.prefilteredEnvIndex = prefilteredEnvSrv;
				constants.envBrdfLutIndex = envBrdfLutSrv;
				constants.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
				// ---- ローカル反射プローブ(サイズ降順配列。生成構造体はゼロ初期化 = index 0 が有効値なので
				//      無効は 0xFFFFFFFF を明示)。 ----
				constants.reflectionProbeBufferIndex = reflectionProbeBufferSrv;
				constants.reflectionProbeCount = reflectionProbeCount;
				constants.clusterProbeCountIndex = passData.clusterProbeCount.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeCount) : rhi::InvalidBindlessIndex;
				constants.clusterProbeIndicesIndex = passData.clusterProbeIndices.IsValid()
					? registry.GetSrvIndex(passData.clusterProbeIndices) : rhi::InvalidBindlessIndex;
				constants.maxProbesPerCluster = clusterGrid.maxProbesPerCluster;
				constants.ssrReflectionIndex = passData.ssr.IsValid()
					? registry.GetSrvIndex(passData.ssr) : rhi::InvalidBindlessIndex;
				// ---- 適応プローブボリューム GI(無効 index = 未ベイク=空 SH のまま)。 ----
				FillProbeVolumeLightingConstants(constants, probeParams);
				// 髪の太陽の影(タイル数 0 = 無し。無効 index を明示する)。
				constants.hairShadowTileCount = 0u;
				constants.hairShadowTilesIndex = rhi::InvalidBindlessIndex;
				constants.hairShadowDepthIndex = rhi::InvalidBindlessIndex;
				constants.hairShadowLayersIndex = rhi::InvalidBindlessIndex;
				if (hairShadow.valid && passData.hairShadowDepth.IsValid() && passData.hairShadowLayers.IsValid())
				{
					constants.hairShadowTileCount = hairShadow.tileCount;
					constants.hairShadowTilesIndex = hairShadow.tilesSrv;
					constants.hairShadowTilesOffset = hairShadow.tilesOffsetBytes;
					constants.hairShadowDepthIndex = registry.GetSrvIndex(passData.hairShadowDepth);
					constants.hairShadowLayersIndex = registry.GetSrvIndex(passData.hairShadowLayers);
				}
				constants.cloudShadowMapIndex = rhi::InvalidBindlessIndex;
				if (cloudShadow.valid && passData.cloudShadow.IsValid())
				{
					constants.cloudShadowMapIndex = registry.GetSrvIndex(passData.cloudShadow);
					constants.cloudShadowCenterWs = cloudShadow.centerWs;
					constants.cloudShadowAxisU = cloudShadow.axisU;
					constants.cloudShadowAxisV = cloudShadow.axisV;
					constants.cloudShadowInvExtentWs = 1.0f / (std::max)(cloudShadow.extentWs, 1.0e-3f);
				}
				// ---- Clustered(valid のときのみ useClusters=1。無効時は 0 のまま=ポイントライトは全画素ブルート)。 ----
				if (clusterGrid.valid)
				{
					constants.useClusters = 1u;
					constants.clusterLightCountIndex = registry.GetSrvIndex(passData.clusterLightCount);
					constants.clusterLightIndicesIndex = registry.GetSrvIndex(passData.clusterLightIndices);
					constants.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
					constants.clusterGridX = clusterGrid.gridX;
					constants.clusterGridY = clusterGrid.gridY;
					constants.clusterGridZ = clusterGrid.gridZ;
					constants.clusterTileSizePx = clusterGrid.tileSizePx;
					constants.clusterScreenWidth = clusterGrid.screenWidth;
					constants.clusterScreenHeight = clusterGrid.screenHeight;
					constants.clusterZNear = clusterGrid.zNear;
					constants.clusterZFar = clusterGrid.zFar;
				}
				// ---- CSM + ローカルライトシャドウ(充填はプローブキャプチャと共有の FillShadowLightingConstants)。 ----
				ShadowLightingSrvs shadowSrvs{};
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					shadowSrvs.cascades[i] = registry.GetSrvIndex(passData.shadowMaps[i]);
				}
				shadowSrvs.fit = passData.shadowFit.IsValid() ? registry.GetSrvIndex(passData.shadowFit) : rhi::InvalidBindlessIndex;
				shadowSrvs.farShadow = passData.farShadowMap.IsValid() ? registry.GetSrvIndex(passData.farShadowMap) : rhi::InvalidBindlessIndex;
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					shadowSrvs.spots[i] = registry.GetSrvIndex(passData.spotShadowMaps[i]);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						shadowSrvs.points[i] = registry.GetSrvIndex(passData.pointShadowMaps[i]);
					}
				}
				FillShadowLightingConstants(constants, sunShadow, localShadow, shadowSrvs, shadowParams);
				commandContext.SetPipeline(lightingPipeline);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(invViewProj/cameraWorldPos)
				UploadPassConstants(*device, commandContext, constants);
				commandContext.Draw(3, 1, 0, 0); // フルスクリーン三角形
			}) };

		// ---- Blackboard へ正準リソースを発行。以後、SceneColor の**物理実体を差し替えた**パス
		//      (スカイ/雲/TAA)は Set し直す。同一リソースへの上書き(参照スフィア等)は再発行不要
		//      (version-less ハンドル=同一性なので常に最新が読める)。 ----
		ctx.Write<SceneColorProduct>(lighting.output);
		ctx.Write<SceneDepthProduct>(gbuffer.depth);
		ctx.Write<SssDiffuseProduct>(sssDiffuse);
	}

}
