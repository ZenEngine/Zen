#include "DebugViewNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "GBufferNode.h"
#include "SkyNode.h"
#include <ZnCore/AssertionMacros.h>

#include "../../Debug/DebugViewPass.h"
#include "../../Common/HzbPass.h"
#include "../../VisBuffer/MeshletScene.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/TerrainRenderResource.h> // kTerrainRenderWorldDataSlotCount
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MaterialSystem.h>
#include <ZnRenderer/SkyLightFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/RayTracingScene.h>
#include <ZnRenderer/TerrainFeature.h>
#include <ZnCore/Console/Console.h>
#include <ZnRenderCore/RenderGraph/HistoryTexture.h>
#include <ZnRenderCore/IRenderFeature.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <algorithm>
#include <cstdint>
#include <cstring>

namespace zen
{
	namespace
	{
		static CVarInt GCVarTerrainWorldDataView(u8"r.Terrain.WorldDataView", 10,
			u8"表示モード Terrain WorldData(38)で重ねる WorldData 層のスロット: 0 Height 1 Slope 2 Curvature 3 MaterialId 4 Flow 5 Occlusion 6 DistWater 7 DistRoad 8 DistObject 9 Occupancy 10-13 Paint0..3 14 BiomeId 15 BiomeWeight 16 Relief 17 SunExposure");
	}

	void DebugViewNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// Exposure(AfterPostProcess+150。Main/DebugView 共通)の後 = 露出を掛けて表示するモードが同じ成果を読む。
		builder.Phase(RenderPhase::AfterPostProcess, 200).Branches(RenderBranchMask::DebugView)
			.Requires<GBufferProduct>().Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<MeshletCullProduct>()
			.Requires<LightInputsProduct>().Requires<ExposureProduct>().Optional<SsaoProduct>()
			// シェーディング内訳ビュー(ViewMode 21-29)が見る中間結果。どれも「その段が走っていれば読む」
			// だけで、読まないモードでは上流パスが参照カウントでカリングされる(コストゼロ)。
			.Optional<VelocityProduct>().Optional<SsrProduct>().Optional<SssDiffuseProduct>()
			.Optional<FogVolumeProduct>().Optional<ClusterGridProduct>()
			.Produces<FinalColorProduct>();
	}

	DebugViewNode::DebugViewNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_debugViewPass = std::make_unique<DebugViewPass>(context.device, context.shaders, context.psoCache);
	}

	DebugViewNode::~DebugViewNode()
	{

	}

	void DebugViewNode::BuildGraph(RenderFrame& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		const MeshletCullProduct::Type& meshletCullProduct{ ctx.Read<MeshletCullProduct>() };
		const LightInputsProduct::Type& lightInputs{ ctx.Read<LightInputsProduct>() };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		HzbPass* const hzbPass{ ctx.pipeline.FindNode<GBufferNode>() != nullptr ? &ctx.pipeline.FindNode<GBufferNode>()->Hzb() : nullptr };

		RenderGraph& graph{ ctx.graph };
		const RenderScene* const scene{ ctx.scene };
		RenderView& view{ ctx.view };
		const uint32_t width{ ctx.width };
		const uint32_t height{ ctx.height };
		MeshletScene* const meshletScene{ ctx.meshletScene };
		const GBufferOutput& gbuffer{ gbufferProduct.textures };
		const RGTextureHandle sceneColor{ sceneColorIn };
		const RGTextureHandle sceneDepth{ sceneDepthIn };
		const RGTextureHandle ssaoTerm{ OptionalProduct<SsaoProduct>(ctx) };
		const uint32_t skyIrradianceShSrv{ lightInputs.skyIrradianceShSrv };
		const RGTextureHandle phase1HzbTexture{ gbufferProduct.phase1HzbTexture };
		const uint32_t phase1HzbMips{ gbufferProduct.phase1HzbMips };
		const RGTextureHandle visBufferTexture{ gbufferProduct.visBufferTexture };
		const MeshletCullOutputs& meshletCull{ meshletCullProduct.cull };

		// ---- バッファ可視化: 有効時は選択バッファの表示で置き換える。 ----
		// 寄与しないパス(ライティング/スカイ/トーンマップ等)は RenderGraph の参照カウントで自動カリングされる。
		// 表示の真実は **per-view** の ViewMode(ViewportContext 所有→view へ毎フレームコピー)ただ一つ。
		// 旧グローバル CVar r.DebugView は廃止済み(可視化値も ViewMode へ統合)なので、
		// どの viewport(メイン/プレビュー/サムネイル)も自分の設定にだけ従う。
		const int32_t debugViewValue{ DebugViewValueFromViewMode(view.Settings().viewMode) };
		if (debugViewValue > static_cast<int32_t>(DebugViewMode::None) && debugViewValue < static_cast<int32_t>(DebugViewMode::Count))
		{
			// 深度線形化用の near は射影行列(PerspectiveInfiniteReverseRh)の列3 z 成分。
			const float nearPlane{ view.ViewToClip().GetColumn(3).GetZ() };

			DebugViewInputs inputs{};
			// 地形 WorldData ビュー(38): 最初の地形の層を r.Terrain.WorldDataView のスロットで表示する。
			if (scene != nullptr && debugViewValue == static_cast<int32_t>(DebugViewMode::TerrainWorldData))
			{
				inputs.terrainWorldData = scene->GetTerrainFeature().FirstWorldData();
				inputs.terrainWorldDataSlot = static_cast<uint32_t>(std::clamp(GCVarTerrainWorldDataView.Get(), 0, static_cast<int32_t>(kTerrainRenderWorldDataSlotCount) - 1));
			}
			inputs.albedo = gbuffer.baseColor;
			inputs.normal = gbuffer.normal;
			inputs.rm = gbuffer.rm;
			inputs.emissive = gbuffer.emissive; // G-Buffer3(Emissive / MaterialAo モード)
			inputs.depth = sceneDepth;
			inputs.ssao = ssaoTerm;
			inputs.sceneColorHdr = sceneColor;
			// RT 検証(8-10)/アンビエント SH(11)用のグラフ外リソース。RT シーン未構築は invalid のまま
			// (シェーダが暗い赤で明示)。ambientSh は baked 差し替え後の最終値(=ライティングと同じもの)。
			// RT 検証は TLAS の読み手: 需要を出す(RT の消費者ゲートは view より前に判定するので次のフレームから作られる =
			// 切り替えた最初のフレームだけ「RT シーン未構築」の表示。Docs/Design/RayTracing.md §1.1)。
			if (scene != nullptr && DebugViewModeUsesRayTracing(static_cast<DebugViewMode>(debugViewValue)))
			{
				scene->GetRayTracingScene().NoteViewDemand();
			}
			if (scene != nullptr && scene->GetRayTracingScene().IsReady())
			{
				inputs.tlasSrv = scene->GetRayTracingScene().TlasSrv();
				inputs.shadeTableSrv = scene->GetRayTracingScene().ShadeTableSrv();
				inputs.shadeTableOffset = scene->GetRayTracingScene().ShadeTableOffsetBytes();
			}
			inputs.ambientShSrv = skyIrradianceShSrv;
			// シェーディング内訳ビュー(20-28)の入力。不在 = その段が走っていない(シェーダがマゼンタで明示)。
			inputs.velocity = OptionalProduct<VelocityProduct>(ctx);
			inputs.ssr = OptionalProduct<SsrProduct>(ctx);
			inputs.sssDiffuse = OptionalProduct<SssDiffuseProduct>(ctx);
			{
				const FogVolumeProduct::Type fogVolume{ OptionalProduct<FogVolumeProduct>(ctx) };
				inputs.fogVolumeSrv = fogVolume.integratedSrv;
				inputs.fogMaxDistance = fogVolume.maxDistance;
			}
			{
				const ClusteredLightGrid clusterGrid{ OptionalProduct<ClusterGridProduct>(ctx) };
				if (clusterGrid.valid)
				{
					inputs.clusterLightCount = clusterGrid.lightCountBuffer;
					inputs.clusterGrid.gridX = clusterGrid.gridX;
					inputs.clusterGrid.gridY = clusterGrid.gridY;
					inputs.clusterGrid.gridZ = clusterGrid.gridZ;
					inputs.clusterGrid.tileSizePx = clusterGrid.tileSizePx;
					inputs.clusterGrid.maxLightsPerCluster = clusterGrid.maxLightsPerCluster;
					inputs.clusterGrid.zNear = clusterGrid.zNear;
					inputs.clusterGrid.zFar = clusterGrid.zFar;
				}
			}
			// Hi-Z モード(12)は深度ピラミッドを SPD で生成して可視化する。他モードでは生成しない
			//(= コストゼロ)。r.Hzb.Mip で表示レベルを選ぶ。
			if (debugViewValue == static_cast<int32_t>(DebugViewMode::Hzb))
			{
				// 二相化が走ったフレームは **相1 Hi-Z(hzb1)そのもの**を表示して中身を検証する
				// (相2 のオクルージョン入力。ここが garbage なら過剰カリングの直接の証拠)。それ以外は
				// シーン深度から新規生成(従来どおり)。
				if (phase1HzbTexture.IsValid())
				{
					inputs.hzb = phase1HzbTexture;
					inputs.hzbMip = static_cast<uint32_t>(
						std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(phase1HzbMips) - 1));
				}
				else
				{
					const HzbResult hzb{ hzbPass->AddPass(graph, sceneDepth, width, height) };
					inputs.hzb = hzb.texture;
					inputs.hzbMip = static_cast<uint32_t>(
						std::clamp(GCVarHzbMip.Get(), 0, static_cast<int32_t>(hzb.mipLevels) - 1));
				}
			}
			// メッシュレット可視化(13)。r.VisBuffer 0 や「メッシュレット対応インスタンス 0」のときは
			// 無効ハンドルのまま渡す(シェーダが暗いマゼンタで「経路に入っていない」ことを明示する)。
			inputs.visBuffer = visBufferTexture;
			inputs.meshletCounters = meshletCull.counters;
			inputs.meshletDispatchArgs = meshletCull.meshDispatchArgs;
			inputs.meshletVisibleList = meshletCull.visibleList;
			if (GCVarVisBufferOcclusionDebug.Get() != 0) { inputs.meshletOccludedFlags = meshletCull.occludedFlags; }
			inputs.meshletSlotClass = meshletCull.slotClass; // hybrid のときだけ有効
			inputs.swRasterAll = meshletCullProduct.swRasterAll;
			inputs.overdraw = gbufferProduct.overdrawBuffer;           // Overdraw モードのときだけラスタが計上している
			if (meshletScene != nullptr && meshletScene->InstanceCount() > 0)
			{
				inputs.meshletInstancesSrv = meshletScene->InstancesSrv();
				inputs.meshletMeshesSrv = meshletScene->MeshesSrv();
				// アセット同定ビュー(29-32): スロットテーブル(paramOffset / bucketIndex)とバケット別
				// マテリアル情報。どちらも MeshletScene 所有の永続データで、描画は 1 バイトも読まない。
				inputs.meshletSlotsSrv = meshletScene->SlotsSrv();
				inputs.meshletSlotTexturesSrv = meshletScene->SlotTexturesSrv(); // TextureStreaming ビュー(先頭テクスチャ)
				const Span<const uint32_t> bucketInfo{ meshletScene->BucketMaterialInfo() };
				inputs.bucketMaterialInfo = bucketInfo.empty() ? nullptr : bucketInfo.data();
				inputs.bucketCount = static_cast<uint32_t>(bucketInfo.size());
			}
			// TexelDensity のテクスチャ実寸読み(既定レイアウトのバケットのみ)と RT 系(ヒットのベースカラー・マスクの所在)。
			// そのモードのときだけ追跡ハンドルを取る(他モードで graph へ無用な import を足さない)。scene が無い
			// プレビュー/サムネイル view では無効のまま = 参照辺長で代用する / RT は灰・不透明。
			if ((debugViewValue == static_cast<int32_t>(DebugViewMode::TexelDensity)
				|| debugViewValue == static_cast<int32_t>(DebugViewMode::RtAlbedo)
				|| debugViewValue == static_cast<int32_t>(DebugViewMode::RtNormal)
				|| debugViewValue == static_cast<int32_t>(DebugViewMode::RtInstance)) && scene != nullptr)
			{
				inputs.materials = scene->GetMaterialSystem().GraphRef(graph);
			}
			// 露出を掛けて表示するモード(HDR シーンカラー / アンビエント SH 等)は通常描画と同じ露出成果(Exposure ノード)を読む
			// = Auto/Manual の解釈がトーンマップと一致する。他モードは露出 1(状態バッファも渡さない)。
			float manualExposure{ 1.0f };
			const DebugViewMode debugMode{ static_cast<DebugViewMode>(debugViewValue) };
			if (debugMode == DebugViewMode::SceneColorHdr || debugMode == DebugViewMode::AmbientSh
				|| debugMode == DebugViewMode::Luminance || debugMode == DebugViewMode::NumericCheck
				|| debugMode == DebugViewMode::Ssr || debugMode == DebugViewMode::VolumetricFog
				|| debugMode == DebugViewMode::SssDiffuse)
			{
				const ExposureProduct::Type& exposure{ ctx.Read<ExposureProduct>() };
				inputs.autoExposureState = exposure.autoState;
				manualExposure = exposure.manualExposure;
			}
			// 選択アウトライン/ギズモ/軸ナビは AfterOutput の EditorHud が全分岐共通で FinalColor へ乗せる。
			ctx.Write<FinalColorProduct>(_debugViewPass->AddPass(graph, inputs, width, height,
				static_cast<DebugViewMode>(debugViewValue), manualExposure, nearPlane, view));
			return;
		}

		return; // 可視化なし = 通常経路を続行
	}

}
