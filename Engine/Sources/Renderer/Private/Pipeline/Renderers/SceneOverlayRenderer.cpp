#include "SceneOverlayRenderer.h"
#include "../PipelineCommon.h"

#include "../../Editor/GridPass.h"
#include "../../Editor/EditorIconPass.h"
#include "../../Debug/DebugDrawPass.h"
#include "../../Debug/HistoryDebugPass.h"
#include "../../Editor/TerrainBrushRingPass.h"
#include "../../Debug/MicroPolyStatsPass.h"
#include "GBufferRenderer.h"
#include "../../VisBuffer/MeshletStats.h"

#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/TerrainEditSession.h>
#include <ZnRenderer/TerrainRenderResource.h>

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <cstdint>

namespace zen
{
	SceneOverlayRenderer::SceneOverlayRenderer(const RenderPipelineBuildContext& context)
	{
		_debugDrawPass = std::make_unique<DebugDrawPass>(context.device, context.shaders, context.psoCache);
		_historyDebugPass = std::make_unique<HistoryDebugPass>(context.device, context.shaders, context.psoCache);
		_microPolyStatsPass = std::make_unique<MicroPolyStatsPass>(context.device, context.shaders, context.psoCache);
		if (context.settings.editorOverlays)
		{
			_gridPass = std::make_unique<GridPass>(context.device, context.shaders, context.psoCache);
			_editorIconPass = std::make_unique<EditorIconPass>(context.device);
			_terrainBrushRingPass = std::make_unique<TerrainBrushRingPass>(context.device, context.shaders, context.psoCache);
		}
	}

	SceneOverlayRenderer::~SceneOverlayRenderer()
	{

	}

	void SceneOverlayRenderer::AddPasses(RenderFrame& ctx, const RGTextureHandle outputDepth, MeshletStats& meshletStats)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const RGTextureHandle sceneDepth{ outputDepth }; // 出力解像度の深度(内部解像度の FrameSceneColor::depth ではない)
		const FrameDrawLists& drawLists{ ctx.blackboard.Get<FrameDrawLists>() };
		RGTextureHandle ldrColor{ ctx.blackboard.Get<FrameFinalOutput>().color };

		// ---- エディタ床グリッド: tonemap 後の LDR へ Y=0 平面のグリッドを深度テスト付きで
		//      合成する。HDR 段だと exposure×トーンマップで線が飽和するため、あえてここで乗せる。
		//      ON/OFF の真実は view 設定(showGrid)のみ(CVar は持たない)。 ----
		if (_gridPass != nullptr && view.Settings().showGrid)
		{
			ldrColor = _gridPass->AddPass(graph, ldrColor, sceneDepth, view, GridSettings{});
		}

		// ---- エディタ開発アイコン(ライト/プローブ等のビルボード): LDR へ深度テスト付き(PS 手動)で
		//      合成する。ON/OFF の真実は view 設定(showEditorIcons)= OFF なら未収集で空 span。 ----
		if (_editorIconPass != nullptr)
		{
			ldrColor = _editorIconPass->AddPass(graph, ldrColor, sceneDepth, view, drawLists.editorIcon);
		}

		// ---- 地形ブラシの円: 地表の画素だけへ描く(深度から復元した高さ == 地形の WorldData 高さ)。
		//      ブラシ有効かつホバーが地形に当たっているフレームだけ(TerrainBrushSubsystem が毎フレーム置く)。 ----
		if (_terrainBrushRingPass != nullptr && ctx.scene != nullptr)
		{
			const TerrainEditSession& session{ ctx.scene->GetTerrainEditSession() };
			TerrainWorldDataGpu worldData{};
			if (session.BrushPreview().enabled && session.BrushPreviewWorldData(worldData))
			{
				ldrColor = _terrainBrushRingPass->AddPass(graph, ldrColor, sceneDepth, view, session.BrushPreview(), worldData);
			}
		}

		// ---- デバッグ描画(DebugDrawQueue): ライン群を LDR へ乗せる。キューが空なら no-op。 ----
		// CVar は持たない(積まれた線分の有無がそのままトグル)。深度テストは線分ごとに PS で手動。
		// キューはこのビューのシーンのもの(他のシーンの線分は出ない)。シーンの無いビューは描かない。
		ldrColor = _debugDrawPass->AddPass(graph, ldrColor, sceneDepth, view,
			ctx.scene != nullptr ? &ctx.scene->DebugLines() : nullptr);

		// ---- 履歴バッファ検証(r.HistoryDebug): LDR へテンポラル蓄積を適用する(基盤の動作確認用)。 ----
		// mode 1 = 残像(prev が前フレームである証明)、mode 2 = 再投影蓄積(prevViewProj の証明)。
		// HUD(EditorHud)より前 = ギズモ/軸ナビは蓄積に巻き込まれず鮮明なまま。
		// HDR 表示では FinalColor はシーンを含まない透明な層(HdrOutput.md §3)= 蓄積する対象が無いので積まない(SDR 専用)。
		const int32_t historyDebugMode{ GCVarHistoryDebug.Get() };
		if (historyDebugMode != 0 && !view.GetDisplayOutput().IsHdr())
		{
			ldrColor = _historyDebugPass->AddPass(graph, view, ldrColor, sceneDepth, historyDebugMode,
				ctx.state.historyDebugHistory);
		}

		// ---- マイクロポリゴンの描画量の表(stats.MicroPoly): メッシュレットの集計(GBuffer 段が持つ MeshletStats)の直近の値を右上へ。 ----
		// 表示の真実はコンソールのコマンド(off なら何も積まない)。値は読み戻し済み = パス定数で渡す(グラフのリソースは読まない)。
		if (MeshletStats::CurrentOverlayView() != MeshletStats::OverlayView::Off)
		{
			ldrColor = _microPolyStatsPass->AddPass(graph, ldrColor, meshletStats, ctx.outputWidth, ctx.outputHeight);
		}

		ctx.blackboard.Get<FrameFinalOutput>().color = ldrColor;
	}
}
