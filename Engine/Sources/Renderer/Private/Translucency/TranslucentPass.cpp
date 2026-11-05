#include "TranslucentPass.h"
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderCore/DrawListTagRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>
#include <ZnRenderer/PointLightFeature.h>
#include <ZnRenderer/SpotLightFeature.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h> // kPrefilteredMipCount
#include "../Pipeline/InternalProducts.h"
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <algorithm>
#include <cstring>

// パス定数(b2)の生成ミラー。TranslucentPassConstants は ZnShaders/Scene/TranslucentPassConstants.slang の module で、
// それを使う最初のシェーダ(エフェクトのスプライト PS)の生成ヘッダにミラーが出る。
#include <Passes/EffectSprite.PsEffectSprite.g.h>

namespace zen
{
	namespace DrawListTags
	{
		// Renderer モジュールのタグ payout(static init。提出側/消費側はこの const で合流する)。
		const DrawListTag Translucent{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"translucent" }) };
		const DrawListTag TranslucentAfterDof{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"translucentAfterDof" }) };
		const DrawListTag Water{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"water" }) };
		const DrawListTag ShadowReceiver{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"shadowReceiver" }) };
	}


	void FillTranslucentLightingConstants(generated::targets::windows_dx12::gLightingConstantsCB& light,
		const TranslucentLightingInputs& lighting, const TranslucentLightingReads& reads, const RenderGraphRegistry& registry)
	{
		// G-Buffer / SSAO / SSR / 肌は forward では使わない = 無効 index。環境光(空 SH・プリフィルタ・LUT・反射プローブ・GI)は
		// 半透明メッシュの ForwardSurfaceRadiance が遅延と同じ式で読む(粒子・髪は拡散の基底 = GI ボリューム → 空 SH だけ読む)。
	light.baseColorIndex = rhi::InvalidBindlessIndex;
	light.normalIndex = rhi::InvalidBindlessIndex;
	light.rmIndex = rhi::InvalidBindlessIndex;
	light.depthIndex = rhi::InvalidBindlessIndex;
	light.ssaoIndex = rhi::InvalidBindlessIndex;
	light.gbufferEmissiveIndex = rhi::InvalidBindlessIndex; // G-Buffer3 を読まないパス(GBufferEmissiveAoUnlit.md)
	light.sssDiffuseUavIndex = rhi::InvalidBindlessIndex;
	light.sssProfileBufferIndex = rhi::InvalidBindlessIndex; // プロファイルの表なし = パス定数の既定
	light.skyIrradianceShIndex = lighting.skyIrradianceShSrv;
	light.prefilteredEnvIndex = lighting.prefilteredEnvSrv;
	light.prefilteredMipCount = SkyLightFeature::kPrefilteredMipCount;
	light.envBrdfLutIndex = lighting.envBrdfLutSrv;
	light.reflectionProbeBufferIndex = lighting.reflectionProbeBufferSrv;
	light.reflectionProbeCount = lighting.reflectionProbeCount;
	light.clusterProbeCountIndex = reads.clusterProbeCount.IsValid() ? registry.GetSrvIndex(reads.clusterProbeCount) : rhi::InvalidBindlessIndex;
	light.clusterProbeIndicesIndex = reads.clusterProbeIndices.IsValid() ? registry.GetSrvIndex(reads.clusterProbeIndices) : rhi::InvalidBindlessIndex;
	light.maxProbesPerCluster = lighting.clusterGrid.maxProbesPerCluster;
	light.ssrReflectionIndex = rhi::InvalidBindlessIndex;
	FillProbeVolumeLightingConstants(light, lighting.probeVolume); // 無効 = 未ベイク(空 SH のまま)
	light.directionalLightBufferIndex = lighting.directionalLights != nullptr ? lighting.directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
	light.directionalLightCount = lighting.directionalLights != nullptr ? lighting.directionalLights->LightCount() : 0u;
	light.sunTransmittance = lighting.sunTransmittance;
	light.pointLightBufferIndex = lighting.pointLights != nullptr ? lighting.pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
	light.pointLightCount = lighting.pointLights != nullptr ? lighting.pointLights->LightCount() : 0u;
	light.spotLightBufferIndex = lighting.spotLights != nullptr ? lighting.spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
	light.spotLightCount = lighting.spotLights != nullptr ? lighting.spotLights->LightCount() : 0u;
	// 髪の太陽の影(タイル数 0 = 無し。ゼロ初期化は有効 index 0 なので無効 index を明示する)。
	light.hairShadowTileCount = 0u;
	light.hairShadowTilesIndex = rhi::InvalidBindlessIndex;
	light.hairShadowDepthIndex = rhi::InvalidBindlessIndex;
	light.hairShadowLayersIndex = rhi::InvalidBindlessIndex;
	if (lighting.hairShadow.valid && reads.hairShadowDepth.IsValid() && reads.hairShadowLayers.IsValid())
	{
		light.hairShadowTileCount = lighting.hairShadow.tileCount;
		light.hairShadowTilesIndex = lighting.hairShadow.tilesSrv;
		light.hairShadowTilesOffset = lighting.hairShadow.tilesOffsetBytes;
		light.hairShadowDepthIndex = registry.GetSrvIndex(reads.hairShadowDepth);
		light.hairShadowLayersIndex = registry.GetSrvIndex(reads.hairShadowLayers);
	}
	light.cloudShadowMapIndex = rhi::InvalidBindlessIndex;
	if (lighting.cloudShadow.valid && reads.cloudShadow.IsValid())
	{
		light.cloudShadowMapIndex = registry.GetSrvIndex(reads.cloudShadow);
		light.cloudShadowCenterWs = lighting.cloudShadow.centerWs;
		light.cloudShadowAxisU = lighting.cloudShadow.axisU;
		light.cloudShadowAxisV = lighting.cloudShadow.axisV;
		light.cloudShadowInvExtentWs = 1.0f / (std::max)(lighting.cloudShadow.extentWs, 1.0e-3f);
	}
	if (lighting.clusterGrid.valid)
	{
		light.useClusters = 1u;
		light.clusterLightCountIndex = registry.GetSrvIndex(reads.clusterLightCount);
		light.clusterLightIndicesIndex = registry.GetSrvIndex(reads.clusterLightIndices);
		light.maxLightsPerCluster = lighting.clusterGrid.maxLightsPerCluster;
		light.clusterGridX = lighting.clusterGrid.gridX;
		light.clusterGridY = lighting.clusterGrid.gridY;
		light.clusterGridZ = lighting.clusterGrid.gridZ;
		light.clusterTileSizePx = lighting.clusterGrid.tileSizePx;
		light.clusterScreenWidth = lighting.clusterGrid.screenWidth;
		light.clusterScreenHeight = lighting.clusterGrid.screenHeight;
		light.clusterZNear = lighting.clusterGrid.zNear;
		light.clusterZFar = lighting.clusterGrid.zFar;
	}
	ShadowLightingSrvs shadowSrvs{};
	for (uint32_t i{ 0 }; i < lighting.sun.count; ++i)
	{
		shadowSrvs.cascades[i] = registry.GetSrvIndex(reads.shadowMaps[i]);
	}
	shadowSrvs.fit = reads.shadowFit.IsValid() ? registry.GetSrvIndex(reads.shadowFit) : rhi::InvalidBindlessIndex;
	shadowSrvs.farShadow = reads.farShadowMap.IsValid() ? registry.GetSrvIndex(reads.farShadowMap) : rhi::InvalidBindlessIndex;
	for (uint32_t i{ 0 }; i < lighting.local.spotCount; ++i)
	{
		shadowSrvs.spots[i] = registry.GetSrvIndex(reads.spotShadowMaps[i]);
	}
	if (lighting.local.pointEnabled)
	{
		for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
		{
			shadowSrvs.points[i] = registry.GetSrvIndex(reads.pointShadowMaps[i]);
		}
	}
	FillShadowLightingConstants(light, lighting.sun, lighting.local, shadowSrvs, lighting.shadowParams);
	}

	TranslucentLightingInputs GatherTranslucentLightingInputs(const RenderFrame& ctx)
	{
		const ShadowMapsProduct::Type shadowMaps{ OptionalProduct<ShadowMapsProduct>(ctx) };
		const LightInputsProduct::Type lightInputs{ OptionalProduct<LightInputsProduct>(ctx) };
		TranslucentLightingInputs lighting{};
		lighting.sun = shadowMaps.sun;
		lighting.local = shadowMaps.local;
		lighting.cloudShadow = OptionalProduct<CloudShadowProduct>(ctx);
		lighting.hairShadow = OptionalProduct<HairShadowMapsProduct>(ctx).shadow;
		lighting.clusterGrid = OptionalProduct<ClusterGridProduct>(ctx);
		lighting.pointLights = lightInputs.pointLights;
		lighting.spotLights = lightInputs.spotLights;
		lighting.directionalLights = lightInputs.directionalLights;
		lighting.skyIrradianceShSrv = lightInputs.skyIrradianceShSrv;
		lighting.prefilteredEnvSrv = lightInputs.prefilteredEnvSrv;
		lighting.envBrdfLutSrv = lightInputs.envBrdfLutSrv;
		lighting.reflectionProbeBufferSrv = lightInputs.reflectionProbeBufferSrv;
		lighting.reflectionProbeCount = lightInputs.reflectionProbeCount;
		lighting.probeVolume = MakeProbeVolumeLightingParams(OptionalProduct<ProbeBakeProduct>(ctx).volume);
		lighting.sunTransmittance = OptionalProduct<SunTransmittanceProduct>(ctx).camera;
		if (shadowMaps.csmRenderer != nullptr && shadowMaps.localRenderer != nullptr)
		{
			lighting.shadowParams = MakeShadowLightingParams(*shadowMaps.csmRenderer, *shadowMaps.localRenderer, 0u);
			lighting.farShadow = shadowMaps.farShadow;
			ApplyFarShadowLightingParams(lighting.shadowParams, lighting.farShadow); // 半透明も遠景影を受ける
		}
		return lighting;
	}

	RGTextureHandle TranslucentPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting,
		const RGTextureHandle oceanCopyColor, const RGTextureHandle oceanCopyDepth)
	{
		if (packets.empty())
		{
			return sceneColor; // 半透明なし = パス自体を積まない(恒常コスト 0)
		}
		// SceneColorHdr へ Load で重ねる(premultiplied。alpha は温存 = PSO 側 Zero/One)。
		return AddDrawPass(graph, u8"Translucent", sceneColor, rhi::RenderTargetAction::Load_Store, LinearColor{},
			sceneDepth, view, packets, lighting, oceanCopyColor, oceanCopyDepth);
	}

	RGTextureHandle TranslucentPass::AddSeparateLayerPass(RenderGraph& graph, RGTextureHandle sceneDepth, RenderView& view,
		Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting)
	{
		if (packets.empty())
		{
			return RGTextureHandle{}; // 層なし = PostProcess は合成を積まない
		}
		// 層(TranslucencyPass.md §10): rgb = premultiplied の色(クリア 0)/ a = 透過率(クリア 1。PSO が dst.a × (1 − src.a) で蓄積)。
		// 形式は SceneColorHdr と同じ(半透明 forward PSO の RTV 契約を共有する)。
		rhi::TextureDesc layerDesc{};
		layerDesc.width = view.Width();
		layerDesc.height = view.Height();
		layerDesc.format = kSceneColorHdrFormat;
		layerDesc.usage = rhi::TextureUsage::RenderTarget | rhi::TextureUsage::ShaderResource;
		layerDesc.clearColor[0] = 0.0f;
		layerDesc.clearColor[1] = 0.0f;
		layerDesc.clearColor[2] = 0.0f;
		layerDesc.clearColor[3] = 1.0f;
		const RGTextureHandle layer{ graph.CreateTexture(u8"SeparateTranslucency", layerDesc) };
		return AddDrawPass(graph, u8"TranslucentAfterDof", layer, rhi::RenderTargetAction::Clear_Store,
			LinearColor{ 0.0f, 0.0f, 0.0f, 1.0f }, sceneDepth, view, packets, lighting, RGTextureHandle{}, RGTextureHandle{});
	}

	RGTextureHandle TranslucentPass::AddDrawPass(RenderGraph& graph, const char8_t* passName, const RGTextureHandle target,
		const rhi::RenderTargetAction targetAction, const LinearColor& clearColor, const RGTextureHandle sceneDepth, RenderView& view,
		Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting,
		const RGTextureHandle oceanCopyColor, const RGTextureHandle oceanCopyDepth)
	{
		// b0/b1 は packet が運ぶ。パスは b2(TranslucentPassConstants: シーン深度 SRV = ソフトフェード)を全 packet の前に 1 回だけ設定する。
		struct TranslucentPassData
		{
			RGTextureHandle output{};
			RGTextureSRV depth{};
			Span<const DrawPacket> packets{};
			// ライティングを受ける粒 / lit の半透明メッシュが読む照明資源(遅延 / 水 / 霧と同じ宣言)。
			TranslucentLightingReads lighting{};
		};
		const TranslucentPassData& pass{ graph.AddRasterPass<TranslucentPassData>(
			passName,
			[&](RasterPassBuilder& builder, TranslucentPassData& passData)
			{
				passData.output = targetAction == rhi::RenderTargetAction::Clear_Store
					? builder.UseColorTarget(graph.CreateRTV(target), targetAction, clearColor)
					: builder.UseColorTarget(graph.CreateRTV(target), targetAction);
				// 深度は read-only(テストのみ)。半透明は深度を書かない(TranslucencyPass.md §2)。
				(void)builder.UseDepthTarget(graph.CreateDSV(sceneDepth),
					rhi::DepthStencilTargetAction::Load_Store, 0.0f, /*readOnly=*/true);
				// 同じ深度を SRV でも読む(ソフトフェード)。read × read は readUnion で DsvRead + SrvPixel に合成される。
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvPixel);
				// 海洋 forward の不透明シーンコピー(packet は bindless の安定 SRV で読む。宣言は
				// コピー CS → このパスの状態遷移をグラフ内に張るため)。
				if (oceanCopyColor.IsValid())
				{
					(void)builder.Read(graph.CreateSRV(oceanCopyColor), rhi::PipelineAccess::SrvPixel);
				}
				if (oceanCopyDepth.IsValid())
				{
					(void)builder.Read(graph.CreateSRV(oceanCopyDepth), rhi::PipelineAccess::SrvPixel);
				}
				DeclareTranslucentLightingReads(builder, graph, lighting, rhi::PipelineAccess::SrvPixel, passData.lighting);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[device = &_device, width = view.Width(), height = view.Height(), lighting](
				const RenderGraphRegistry& registry, const TranslucentPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gTranslucentPassCB constants{};
				constants.sceneDepthSrv = registry.GetSrvIndex(passData.depth);
				constants.width = width;
				constants.height = height;
				// 照明(b2 のネスト。遅延 / 水 / 霧と同じ充填)。
				generated::targets::windows_dx12::gLightingConstantsCB light{};
				FillTranslucentLightingConstants(light, lighting, passData.lighting, registry);
				static_assert(sizeof(constants.lighting) == sizeof(light), "LightingPassConstants のネストと遅延ミラーのレイアウトが一致すること");
				std::memcpy(&constants.lighting, &light, sizeof(light));
				UploadPassConstants(*device, commandContext, constants);
				// PSO/b0/b1 は packet が運ぶ(遠→手前ソート済み。GBuffer リストと同じ規約)。SceneColorHdr へ描く packet は
				// TAA 前の HDR 段 = ジッタあり座標、分離半透明の層の packet は TAA 後に合成するので unjittered の b1(提出側が選ぶ)。
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };
		return pass.output;
	}
}
