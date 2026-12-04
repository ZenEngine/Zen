#include "ShadowRenderer.h"
#include "../PipelineCommon.h"
#include "../FrameBlackboardTypes.h"
#include "GBufferRenderer.h"
#include "ShadowRenderer.h"
#include "SkyRenderer.h"

#include "../../Shadow/CascadedShadowRenderer.h"
#include "../../Shadow/FarTerrainShadowRenderer.h"
#include <ZnRenderer/TerrainFeature.h>
#include "../../Shadow/LocalShadowRenderer.h"
#include "../../Shadow/MeshletShadowPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/DirectionalLightFeature.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/GpuLight.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderer/EffectFeature.h>
#include <ZnRenderer/HairFeature.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Math/BoxSphereBound.h>
#include <ZnCore/Math/Frustum.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogShadowCache, Info, All);
		CVarInt GCVarStatsShadowCache(u8"stats.ShadowCache", 0,
			u8"影のキャッシュ(r.Shadow.Cache 2)の統計を stats.ShadowCache.Interval(既定 100)フレームごとにログへ出す: 段ごとの汚れたタイルの平均・全段を捨てた回数・"
			u8"汚した境界の平均・静的 / 動いた後の待ちのインスタンス数。0=Off 1=On");
		CVarInt GCVarStatsShadowCacheInterval(u8"stats.ShadowCache.Interval", 100,
			u8"stats.ShadowCache の集計のフレーム数(1 = 毎フレーム = 汚れたタイルの推移を見る。既定 100)");

		/** stats.ShadowCache の集計(stats.ShadowCache.Interval フレーム。プロセスで 1 つ。複数の viewport が描くと混ざる = 主ビューだけを見るときに使う)。 */
		struct ShadowCacheStatsWindow final
		{
			uint64_t dirtyTiles[4]{};
			uint64_t dirtyAabbs{ 0 };
			uint32_t fullInvalidates{ 0 };
			uint32_t frames{ 0 };
		};
		void AccumulateShadowCacheStats(ShadowCacheStatsWindow& window, const ShadowClipmapFrameStats& stats)
		{
			for (uint32_t level{ 0 }; level < 4; ++level)
			{
				window.dirtyTiles[level] += stats.dirtyTiles[level];
			}
			window.dirtyAabbs += stats.dirtyAabbs;
			window.fullInvalidates += stats.fullInvalidate ? 1u : 0u;
			if (++window.frames < static_cast<uint32_t>((std::max)(GCVarStatsShadowCacheInterval.Get(), 1)))
			{
				return;
			}
			const double n{ static_cast<double>(window.frames) };
			ZEN_LOG(LogShadowCache, Info,
				u8"[ShadowCache] {Frames}f useCache={UseCache} dirtyTiles avg {D0} / {D1} / {D2} / {D3} (of 256) fullInvalidate {Full} "
				u8"dirtyAabbs avg {Aabbs} static {Static} settling {Settling}",
				window.frames, stats.useCache, window.dirtyTiles[0] / n, window.dirtyTiles[1] / n, window.dirtyTiles[2] / n,
				window.dirtyTiles[3] / n, window.fullInvalidates, window.dirtyAabbs / n, stats.staticInstances, stats.settlingInstances);
			window = ShadowCacheStatsWindow{};
		}
		ShadowCacheStatsWindow GShadowCacheStatsWindow{};
		/**
		* 深度に無い受光面のうち面を CPU が持たないもの(粒・髪)の世界の境界箱を、主ビューの視錐台と交わるものだけ graph 寿命の
		* メモリへ集める(受光面の再投影の格子へ箱の矩形を最遠 z で印す。Docs/Design/ShadowReceiverReprojectionGpuFit.md §7)。
		* 画面に無い受光面は印さなくてよい(散布もシーン深度 = 画面の画素だけ)。
		*/
		[[nodiscard]] Span<const BoxSphereBounds> GatherShadowReceiverBounds(RenderGraph& graph, const RenderScene* scene,
			const RenderView& view)
		{
			if (scene == nullptr)
			{
				return {};
			}
			std::vector<BoxSphereBounds> bounds{};
			scene->GetEffectFeature().CollectWorldBounds(bounds);
			const HairFeature& hair{ scene->GetHairFeature() };
			if (hair.InstanceCount() > 0)
			{
				// 髪は r.Hair・正射影・パストレーサで描かないこともあるが、印は余分でも欠けない(保守側)ので条件を写さない。
				std::vector<HairInstanceView> instances{};
				hair.CollectInstances(instances);
				for (const HairInstanceView& instance : instances)
				{
					BoxSphereBounds box{};
					ComputeHairInstanceBoundingSphere(instance, box.center, box.sphereRadius);
					box.boxHalfExtent = Vector3f{ box.sphereRadius, box.sphereRadius, box.sphereRadius };
					bounds.push_back(box);
				}
			}
			if (bounds.empty())
			{
				return {};
			}
			const Frustum frustum{ Frustum::FromViewProjection<DepthConvention::Reversed>(view.GetViewProj()) };
			size_t kept{ 0 };
			for (const BoxSphereBounds& box : bounds)
			{
				if (frustum.Intersects(box.center, box.boxHalfExtent))
				{
					bounds[kept++] = box;
				}
			}
			const Span<BoxSphereBounds> frameBounds{ graph.AllocateFrameArray<BoxSphereBounds>(kept) };
			if (kept > 0)
			{
				std::memcpy(frameBounds.data(), bounds.data(), kept * sizeof(BoxSphereBounds));
			}
			return Span<const BoxSphereBounds>{ frameBounds.data(), frameBounds.size() };
		}
	}

	ShadowRenderer::ShadowRenderer(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_shadowRenderer = std::make_unique<CascadedShadowRenderer>(context.device, context.shaders, context.psoCache);
		_farShadowRenderer = std::make_unique<FarTerrainShadowRenderer>(context.device, context.shaders, context.psoCache);
		_localShadowRenderer = std::make_unique<LocalShadowRenderer>(context.device, context.shaders, context.psoCache);
		_meshletShadowPass = std::make_unique<MeshletShadowPass>(context.device, context.shaders, context.psoCache);
	}

	ShadowRenderer::~ShadowRenderer()
	{

	}

	void ShadowRenderer::AddPasses(RenderFrame& ctx)
	{
		const FrameDrawLists& drawLists{ ctx.blackboard.Get<FrameDrawLists>() };
		const FrameGBuffer& gbufferProduct{ ctx.blackboard.Get<FrameGBuffer>() };
		FrameShadowMaps& shadowMaps{ ctx.blackboard.Create<FrameShadowMaps>() };
		shadowMaps.csmRenderer = _shadowRenderer.get();
		shadowMaps.localRenderer = _localShadowRenderer.get();
		FrameMeshletShadow* const meshletShadowProduct{ &ctx.blackboard.Get<FrameMeshletShadow>() };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const Span<const DrawPacket> shadowPackets{ drawLists.shadow };
		const MeshletShadowContext* const meshletShadow{
			meshletShadowProduct != nullptr && meshletShadowProduct->valid ? &meshletShadowProduct->context : nullptr };

		// ---- 受光面再投影オクルージョン(r.Shadow.Meshlet.Occlusion 2)の入力: 今フレームのシーン深度
		//      (AddShadowPasses は G-Buffer の後 = 確定済み)と、深度描画と同じジッタ入り行列の逆。 ----
		if (meshletShadow != nullptr && meshletShadowProduct->context.occlusionReproject)
		{
			meshletShadowProduct->context.sceneDepth = gbufferProduct.textures.depth;
			meshletShadowProduct->context.sceneWidth = ctx.width;
			meshletShadowProduct->context.sceneHeight = ctx.height;
			meshletShadowProduct->context.invMainViewProj = view.GetViewProj().InverseFast();
			// 深度に無い受光面(Docs/Design/ShadowReceiverReprojectionGpuFit.md §7): 半透明・水面の packet(CollectDrawLists が
			// 同じ条件で集めた ShadowReceiver リスト)と、粒・髪の世界の境界箱(主ビューの視錐台と交わるもの)。
			if (GCVarShadowMeshletOcclusionForwardReceivers.Get() != 0)
			{
				meshletShadowProduct->context.forwardReceivers = drawLists.shadowReceiver;
				meshletShadowProduct->context.receiverBounds = GatherShadowReceiverBounds(graph, scene, view);
			}
		}

		// ---- CSM: 太陽(先頭 DirectionalLight)のカスケード深度パス群。r.Shadow=0/ライト無しは count=0
		//      (ライティング側で shadow=1 に落ちる=旧挙動)。packet は ShadowDepth リスト(洗い済み)。 ----
		ShadowOutput& sunShadow{ shadowMaps.sun };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			GpuDirectionalLight sun{};
			const DirectionalLightFeature& dirFeature{ scene->GetDirectionalLightFeature() };
			if (dirFeature.TryGetFirstLight(sun) && dirFeature.FirstLightCastsShadows())
			{
				// 影の範囲は太陽のライトが持つ場面の値。CVar は品質用の倍率だけを掛ける。
				const DirectionalLightShadowSettings sunShadowSettings{ dirFeature.FirstLightShadowSettings() };
				_shadowRenderer->Settings().distance = sunShadowSettings.distance * (std::max)(GCVarShadowDistanceScale.Get(), 0.0f);
				_shadowRenderer->Settings().sdsm = GCVarShadowSdsm.Get() != 0;
				// 真 SDSM(r.Shadow.SDSM.Gpu): 今フレームのシーン深度を渡すと GPU フィット(遅延ゼロ)。
				// AddShadowPasses は G-Buffer の後に呼ばれる(Render のステージ順)前提。
				const RGTextureHandle gpuFitDepth{
					(GCVarShadowSdsm.Get() != 0 && GCVarShadowSdsmGpu.Get() != 0)
						? gbufferProduct.textures.depth : RGTextureHandle{} };
				const Vector3f sunDirection{ sun.direction[0], sun.direction[1], sun.direction[2] };
				const int32_t cacheMode{ GCVarShadowCache.Get() };
				// 世界固定のクリップマップ + 影のキャッシュ(Docs/Design/ShadowCache.md)は透視の主ビューだけ(正射影のエディタビューは従来)。
				if (cacheMode != 0 && !view.IsOrthographic())
				{
					ShadowClipmapPassInputs clipmapInputs{};
					clipmapInputs.mode = cacheMode >= 2 ? 2u : 1u;
					clipmapInputs.forceRebuild = GCVarShadowCacheForceRebuild.Get() != 0;
					clipmapInputs.invalidateCounter = GShadowCacheInvalidateCounter.load(std::memory_order::relaxed);
					clipmapInputs.settleFrames = static_cast<uint32_t>((std::max)(GCVarShadowCacheSettleFrames.Get(), 0));
					clipmapInputs.debugSkipStaticRedraw = GCVarShadowCacheDebugSkipStaticRedraw.Get() != 0;
					clipmapInputs.materials = &scene->GetMaterialSystem();
					clipmapInputs.collections = &scene->GetMaterialCollectionBuffer();
					sunShadow = _shadowRenderer->AddClipmapPasses(graph, view, sunDirection, shadowPackets, meshletShadow, clipmapInputs);
					if (GCVarStatsShadowCache.Get() != 0)
					{
						AccumulateShadowCacheStats(GShadowCacheStatsWindow, _shadowRenderer->LastClipmapStats());
					}
				}
				else
				{
					sunShadow = _shadowRenderer->AddPasses(graph, view, sunDirection, shadowPackets, meshletShadow, gpuFitDepth);
				}

				// ---- 遠景影(地形カスケード): 近景の外側。地形が無ければ valid=false(ライティングは従来どおり)。 ----
				if (GCVarShadowFar.Get() != 0 && sunShadow.count > 0)
				{
					FarShadowSettings& farSettings{ _farShadowRenderer->Settings() };
					farSettings.distance = sunShadowSettings.farDistance;
					farSettings.normalBiasScale = GCVarShadowFarNormalBias.Get();
					farSettings.receiverHeightMargin = sunShadowSettings.farReceiverHeight;
					farSettings.casterReach = sunShadowSettings.farCasterReach;
					shadowMaps.farShadow = _farShadowRenderer->AddPass(graph, scene->GetTerrainFeature(), view.GetCameraPosition(), sunDirection);
				}
			}
		}

		// ---- ローカルライトシャドウ: スポット=先頭 4 灯 / ポイント=先頭 1 灯(r.Shadow に連動)。 ----
		LocalShadowOutput& localShadow{ shadowMaps.local };
		if (scene != nullptr && GCVarShadow.Get() != 0)
		{
			localShadow = _localShadowRenderer->AddPasses(graph,
				&scene->GetSpotLightFeature(), &scene->GetPointLightFeature(),
				shadowPackets, meshletShadow, drawLists.shadowDistance);
		}
	}

}
