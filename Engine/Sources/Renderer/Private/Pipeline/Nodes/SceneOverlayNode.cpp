#include "SceneOverlayNode.h"
#include "../PipelineCommon.h"

#include "../../Editor/GridPass.h"
#include "../../Editor/EditorIconPass.h"
#include "../../Debug/DebugDrawPass.h"
#include "../../Debug/HistoryDebugPass.h"
#include "../../Editor/TerrainBrushRingPass.h"
#include "../../Debug/MicroPolyStatsPass.h"
#include "GBufferNode.h"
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
	void SceneOverlayNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// AfterOutput の既定は全分岐だが、深度を読むので Main に限定する(ヘッダ参照)。
		// 深度は OutputColor(出力解像度。Upscale が揃える)から読む。SceneDepth(内部解像度)ではない = 解像度の契約を成果名で守る。
		builder.Phase(RenderPhase::AfterOutput, 0).Branches(RenderBranchMask::Main)
			.Requires<OutputColorProduct>().Requires<DrawListsProduct>()
			.Modifies<FinalColorProduct>();
	}

	SceneOverlayNode::SceneOverlayNode(const RenderPipelineBuildContext& context)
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

	SceneOverlayNode::~SceneOverlayNode()
	{

	}

	void SceneOverlayNode::BuildGraph(RenderFrame& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		RenderView& view{ ctx.view };
		const RGTextureHandle sceneDepth{ ctx.Read<OutputColorProduct>().depth }; // 出力解像度の深度(Upscale の成果)
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		RGTextureHandle ldrColor{ ctx.Read<FinalColorProduct>() };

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

		// ---- マイクロポリゴンの描画量の表(stats.MicroPoly): メッシュレットの集計(GBuffer ノードが持つ MeshletStats)の直近の値を右上へ。 ----
		// 表示の真実はコンソールのコマンド(off なら何も積まない)。値は読み戻し済み = パス定数で渡す(グラフのリソースは読まない)。
		if (MeshletStats::CurrentOverlayView() != MeshletStats::OverlayView::Off)
		{
			if (GBufferNode* const gbuffer{ ctx.pipeline.FindNode<GBufferNode>() }; gbuffer != nullptr)
			{
				ldrColor = _microPolyStatsPass->AddPass(graph, ldrColor, gbuffer->Stats(), ctx.outputWidth, ctx.outputHeight);
			}
		}

		ctx.Write<FinalColorProduct>(ldrColor);
	}
}
