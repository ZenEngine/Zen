#pragma once

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <memory>

namespace zen
{
	class MeshletStats;
	class GridPass;
	class EditorIconPass;
	class DebugDrawPass;
	class HistoryDebugPass;
	class TerrainBrushRingPass;
	class MicroPolyStatsPass;

	/**
	* シーン深度を読むオーバーレイ(AfterOutput+0 / **Main のみ**): 床グリッド / エディタ開発アイコン / デバッグ描画 / 履歴検証を
	* LDR(FinalColor)へ深度テスト付きで合成する(深度は OutputColor = 出力解像度)。置き換え表示(Wireframe / DebugView)では走らない — 深度 SRV の Read が
	* 可視化モードの参照カウントカリング(表示に寄与しないパスの自動削除)を壊すため。深度を読まないオーバーレイは EditorHud。
	* グリッド/アイコンは RenderPipelineDesc.editorOverlays のときだけ持つ。デバッグ描画/履歴検証/マイクロポリゴンの表(stats.MicroPoly)はゲーム view でも持つ。
	*/
	class SceneOverlayRenderer final
	{
	public:
		explicit SceneOverlayRenderer(const RenderPipelineBuildContext& context);
		~SceneOverlayRenderer();

		/** outputDepth = 出力解像度の深度(AddUpscale の結果)。meshletStats = stats.MicroPoly の表の出どころ。 */
		void AddPasses(RenderFrame& ctx, RGTextureHandle outputDepth, MeshletStats& meshletStats);

	private:
		std::unique_ptr<GridPass> _gridPass;                 // エディタ床グリッド(view 設定 showGrid)
		std::unique_ptr<EditorIconPass> _editorIconPass;     // エディタ開発アイコン(view 設定 showEditorIcons)
		std::unique_ptr<DebugDrawPass> _debugDrawPass;       // デバッグ描画フラッシュ(DebugDrawQueue のライン群)
		std::unique_ptr<HistoryDebugPass> _historyDebugPass; // 履歴バッファ検証(r.HistoryDebug)
		std::unique_ptr<TerrainBrushRingPass> _terrainBrushRingPass; // 地形ブラシの円(エディタ実機・地表へ描く)
		std::unique_ptr<MicroPolyStatsPass> _microPolyStatsPass;     // マイクロポリゴンの描画量の表(stats.MicroPoly。深度は読まない)
	};
}
