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
		const DrawListTag Water{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"water" }) };
	}

	RGTextureHandle TranslucentPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets, const TranslucentLightingInputs& lighting,
		const RGTextureHandle oceanCopyColor, const RGTextureHandle oceanCopyDepth)
	{
		// b0/b1 は packet が運ぶ。パスは b2(TranslucentPassConstants: シーン深度 SRV = ソフトフェード)を全 packet の前に 1 回だけ設定する。
		if (packets.empty())
		{
			return sceneColor; // 半透明なし = パス自体を積まない(恒常コスト 0)
		}

		struct TranslucentPassData
		{
			RGTextureHandle output{};
			RGTextureSRV depth{};
			Span<const DrawPacket> packets{};
			// ライティングを受ける粒(Renderer.Lit)が読む照明資源(遅延 / 水 / 霧と同じ宣言)。
			RGTextureSRV shadowMaps[ShadowOutput::kCascadeCount]{};
			RGBufferReadAccess shadowFit{};
			RGTextureSRV spotShadowMaps[LocalShadowOutput::kMaxShadowedSpots]{};
			RGTextureSRV pointShadowMaps[LocalShadowOutput::kPointFaces]{};
			RGTextureSRV cloudShadow{};
			RGBufferReadAccess clusterLightCount{};
			RGBufferReadAccess clusterLightIndices{};
		};
		const ShadowOutput& sunShadow{ lighting.sun };
		const LocalShadowOutput& localShadow{ lighting.local };
		const CloudShadowMapOutput& cloudShadow{ lighting.cloudShadow };
		const ClusteredLightGrid& clusterGrid{ lighting.clusterGrid };
		const TranslucentPassData& pass{ graph.AddRasterPass<TranslucentPassData>(
			u8"Translucent",
			[&](RasterPassBuilder& builder, TranslucentPassData& passData)
			{
				passData.output = builder.UseColorTarget(
					graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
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
				for (uint32_t i{ 0 }; i < sunShadow.count; ++i)
				{
					passData.shadowMaps[i] = builder.Read(graph.CreateSRV(sunShadow.maps[i]), rhi::PipelineAccess::SrvPixel);
				}
				if (sunShadow.fitBuffer.IsValid())
				{
					passData.shadowFit = builder.Read(sunShadow.fitBuffer, rhi::PipelineAccess::SrvPixel);
				}
				for (uint32_t i{ 0 }; i < localShadow.spotCount; ++i)
				{
					passData.spotShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.spotMaps[i]), rhi::PipelineAccess::SrvPixel);
				}
				if (localShadow.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						passData.pointShadowMaps[i] = builder.Read(graph.CreateSRV(localShadow.pointMaps[i]), rhi::PipelineAccess::SrvPixel);
					}
				}
				if (cloudShadow.valid)
				{
					passData.cloudShadow = builder.Read(graph.CreateSRV(cloudShadow.map), rhi::PipelineAccess::SrvPixel);
				}
				if (clusterGrid.valid)
				{
					passData.clusterLightCount = builder.Read(clusterGrid.lightCountBuffer, rhi::PipelineAccess::SrvPixel);
					passData.clusterLightIndices = builder.Read(clusterGrid.lightIndicesBuffer, rhi::PipelineAccess::SrvPixel);
				}
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[device = &_device, width = view.Width(), height = view.Height(), lighting](
				const RenderGraphRegistry& registry, const TranslucentPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gTranslucentPassCB constants{};
				constants.sceneDepthSrv = registry.GetSrvIndex(passData.depth);
				constants.width = width;
				constants.height = height;
				// 照明(b2 のネスト。遅延 / 水 / 霧と同じ充填。G-Buffer / IBL / GI は粒では使わない = 無効 index)。
				generated::targets::windows_dx12::gLightingConstantsCB light{};
				light.baseColorIndex = rhi::InvalidBindlessIndex;
				light.normalIndex = rhi::InvalidBindlessIndex;
				light.rmIndex = rhi::InvalidBindlessIndex;
				light.depthIndex = rhi::InvalidBindlessIndex;
				light.ssaoIndex = rhi::InvalidBindlessIndex;
				light.sssDiffuseUavIndex = rhi::InvalidBindlessIndex;
				light.skyIrradianceShIndex = lighting.skyIrradianceShSrv;
				light.prefilteredEnvIndex = rhi::InvalidBindlessIndex;
				light.envBrdfLutIndex = rhi::InvalidBindlessIndex;
				light.reflectionProbeBufferIndex = rhi::InvalidBindlessIndex;
				light.clusterProbeCountIndex = rhi::InvalidBindlessIndex;
				light.clusterProbeIndicesIndex = rhi::InvalidBindlessIndex;
				light.ssrReflectionIndex = rhi::InvalidBindlessIndex;
				light.probeIndexGridIndex = rhi::InvalidBindlessIndex;
				light.probeBrickMetaIndex = rhi::InvalidBindlessIndex;
				light.probePoolIndex = rhi::InvalidBindlessIndex;
				light.directionalLightBufferIndex = lighting.directionalLights != nullptr ? lighting.directionalLights->BufferSrv() : rhi::InvalidBindlessIndex;
				light.directionalLightCount = lighting.directionalLights != nullptr ? lighting.directionalLights->LightCount() : 0u;
				light.sunTransmittance = lighting.sunTransmittance;
				light.pointLightBufferIndex = lighting.pointLights != nullptr ? lighting.pointLights->BufferSrv() : rhi::InvalidBindlessIndex;
				light.pointLightCount = lighting.pointLights != nullptr ? lighting.pointLights->LightCount() : 0u;
				light.spotLightBufferIndex = lighting.spotLights != nullptr ? lighting.spotLights->BufferSrv() : rhi::InvalidBindlessIndex;
				light.spotLightCount = lighting.spotLights != nullptr ? lighting.spotLights->LightCount() : 0u;
				light.cloudShadowMapIndex = rhi::InvalidBindlessIndex;
				if (lighting.cloudShadow.valid && passData.cloudShadow.IsValid())
				{
					light.cloudShadowMapIndex = registry.GetSrvIndex(passData.cloudShadow);
					light.cloudShadowCenterWs = lighting.cloudShadow.centerWs;
					light.cloudShadowAxisU = lighting.cloudShadow.axisU;
					light.cloudShadowAxisV = lighting.cloudShadow.axisV;
					light.cloudShadowInvExtentWs = 1.0f / (std::max)(lighting.cloudShadow.extentWs, 1.0e-3f);
				}
				if (lighting.clusterGrid.valid)
				{
					light.useClusters = 1u;
					light.clusterLightCountIndex = registry.GetSrvIndex(passData.clusterLightCount);
					light.clusterLightIndicesIndex = registry.GetSrvIndex(passData.clusterLightIndices);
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
					shadowSrvs.cascades[i] = registry.GetSrvIndex(passData.shadowMaps[i]);
				}
				shadowSrvs.fit = passData.shadowFit.IsValid() ? registry.GetSrvIndex(passData.shadowFit) : rhi::InvalidBindlessIndex;
				for (uint32_t i{ 0 }; i < lighting.local.spotCount; ++i)
				{
					shadowSrvs.spots[i] = registry.GetSrvIndex(passData.spotShadowMaps[i]);
				}
				if (lighting.local.pointEnabled)
				{
					for (uint32_t i{ 0 }; i < LocalShadowOutput::kPointFaces; ++i)
					{
						shadowSrvs.points[i] = registry.GetSrvIndex(passData.pointShadowMaps[i]);
					}
				}
				FillShadowLightingConstants(light, lighting.sun, lighting.local, shadowSrvs, lighting.shadowParams);
				static_assert(sizeof(constants.lighting) == sizeof(light), "LightingPassConstants のネストと遅延ミラーのレイアウトが一致すること");
				std::memcpy(&constants.lighting, &light, sizeof(light));
				UploadPassConstants(*device, commandContext, constants);
				// TAA 前の HDR 段 = ジッタあり座標で描く(unjittered 規約は TAA 後オーバーレイのもの)。
				// PSO/b0/b1 は packet が運ぶ(遠→手前ソート済み。GBuffer リストと同じ規約)。
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };
		return pass.output;
	}
}
