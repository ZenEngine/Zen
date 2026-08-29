#pragma once
#include <cstdint>

namespace zen
{
	/**
	* view の表示モード(表示の真実は **per-view** の RenderViewSettings.viewMode ただ一つ)。
	* 先頭はユーザー向けの curated セット、Depth 以降は開発者向けのバッファ可視化
	* (旧グローバル CVar r.DebugView = DebugViewMode をここへ統合した。グローバル系統は廃止済みで、
	* メインビューポートは viewport.viewmode、プレビュー窓は preview.viewmode がこれを書く)。
	*/
	enum class ViewMode : uint8_t
	{
		Lit = 0,
		Unlit,       // 1: ライティング無し(ジオメトリ=アルベド、背景=空。DebugViewPass の Unlit モード)
		BaseColor,   // 2
		WorldNormal, // 3
		Roughness,   // 4
		Metallic,    // 5
		Wireframe,   // 6: ワイヤフレーム(全ジオメトリを線描画で置き換え。WireframePass)

		// ---- ここから開発者向けバッファ可視化(旧 DebugViewMode の統合分) ----
		Depth,               // 7: 線形化深度
		Ssao,                // 8: SSAO AO term
		SceneColorHdr,       // 9: HDR シーンカラー(トーンマップ前)
		RtAlbedo,            // 10: カメラレイの RayQuery(TLAS/シェーディングテーブル検証)
		RtNormal,            // 11: レイヒットの幾何法線
		RtInstance,          // 12: エントリ index の色分け(インスタンス/ジオメトリ境界)
		AmbientSh,           // 13: 現在の拡散アンビエント SH(gi.bakeprobe 前後の比較)
		Hzb,                 // 14: 深度ピラミッド(Hi-Z)。GPU オクルージョンカリングの土台の確認用
		Meshlet,             // 15: VisBuffer のメッシュレット分割(要 r.VisBuffer 1)
		PipelineAttribution, // 16: 経路色分け(緑=VisBuffer/メッシュレット 赤=レガシー)
		// ---- マイクロポリゴン(MPH)デバッグビュー(GDC2026 Anvil p91/p94 相当。要 r.VisBuffer 1) ----
		TriangleDensity,     // 17: 三角形のスクリーン面積(緑=1三角形/px・青=粗い・赤=1px未満=SW ラスタ向き)
		ClusterLod,          // 18: クラスタ LOD 段(cullInfo.lodError×maxScale の log2 バンドで着色)
		RasterClass,         // 19: SW/HW ラスタ帰属(hybrid の slotClass。非 hybrid は全 HW 色)
		Overdraw,            // 20: 画素あたりのラスタ回数(HW 経路の PS カウンタ。SW/masked は非計上)

		Count
	};

	enum class ExposureMode : uint8_t
	{
		Auto = 0, // ヒストグラム自動露出(r.AutoExposure が全体スイッチ)
		Manual,   // 固定露出(アセットプレビュー等、カメラ移動で明るさが揺れてほしくない view)
	};

	struct ExposureSettings final
	{
		ExposureMode mode{ ExposureMode::Auto };
		/** Manual 時の EV100。線形露出への変換は AutoExposurePass と同じ定式化(1 / (1.2·2^EV100))。 */
		float manualEV100{ 0.0f };
	};

	/**
	* view 単位の永続的な描画設定。**所有者は ViewportContext**(Engine)で、結線層(RenderViewport)が
	* 毎フレーム RenderView へコピーし、RenderPipeline はそれを読むだけ。
	* CVar は新規 viewport の既定値やデバッグ操作に限定し、描画中の真実にはしない。
	*/
	struct RenderViewSettings final
	{
		ViewMode viewMode{ ViewMode::Lit };
		ExposureSettings exposure{};
		/** エディタ床グリッドの表示(editorOverlays パイプラインのみ有効)。 */
		bool showGrid{ true };
		/**
		* エディタ開発アイコン(ライト/プローブ等のビルボードスプライト)の表示
		* (editorOverlays パイプラインのみ有効)。プレビュー/サムネイル viewport は false にする。
		*/
		bool showEditorIcons{ true };
		/**
		* メッシュ統計オーバーレイ(editorOverlays パイプラインのみ有効)。アセットプレビュー窓が
		* 表示中メッシュの値を毎フレーム書く(値も per-view のここが真実。MeshStatsPass が S2H 印字)。
		*/
		bool showMeshStats{ false };
		uint32_t meshStatsTriangleCount{ 0 }; // ポリゴン数(三角形)
		uint32_t meshStatsVertexCount{ 0 };   // 頂点数(cooked レンダー頂点)
		uint32_t meshStatsUvChannelCount{ 0 }; // UV チャネル数
		/**
		* ビューポート右上のワールド座標軸ナビ表示(editorOverlays パイプラインのみ有効)。
		* サムネイル viewport は false にする。
		*/
		bool showViewAxes{ true };
		/**
		* HDR 環境(外部キューブ)を背景に描くか。false = 環境は IBL にだけ使い、背景は無地チェッカー
		* (アセットプレビューの「背景表示」トグル。パイプライン desc の environmentBackground=false は
		* サムネイル用の恒久 OFF で、こちらは view 単位の切替)。
		*/
		bool showEnvironmentBackground{ true };
		/** 環境背景のぼかし(サンプルする mip。0 = 鮮明)。IBL には影響しない(背景の見た目だけ)。 */
		float environmentBackgroundBlur{ 0.0f };
	};
}
