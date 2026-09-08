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
		/**
		* Manual 時の **物理 EV100**(実世界の露出値。16 ≈ 快晴日中)。線形露出への変換は
		* 自動露出と同じ経路(PhysicalEv100ToMeasurement → ExposureFromEv100)を通る。
		* 旧実装はプリ露出のシフトを掛けておらず、名前に反して計測空間の値だった
		* (既定 0 が実質 物理 16 相当)。既定値はその見た目を保つよう物理 16 へ置き直してある。
		*/
		float manualEV100{ 16.0f };
	};

	/**
	* 被写界深度(Docs/Design/PostProcessDofMotionBlur.md)。物理カメラで指定する: 薄レンズ近似で
	* CoC = (f²/N)/(S−f) · |d−S|/d(mm)→ センサー幅で px 化。無効時はパスを積まない。
	*/
	struct DepthOfFieldSettings final
	{
		bool enabled{ false };
		float focusDistance{ 5.0f };   // 合焦距離 S(m)
		float fStop{ 2.8f };           // F 値 N(小さいほど浅い)
		float focalLengthMm{ 50.0f };  // 焦点距離 f(mm)
		float sensorWidthMm{ 36.0f };  // センサー幅(mm。フルサイズ 36)
		float maxCocPixels{ 24.0f };   // CoC の上限(全解像度 px)
		uint32_t bladeCount{ 6 };      // 絞り羽根の枚数(0 or <3 = 円)
		float bladeRotation{ 0.0f };   // 羽根の回転(rad)
		float vignetteStrength{ 0.4f };// 口径食(0 = なし。画面端でボケが猫目に欠ける)
		float scatterThreshold{ 4.0f };// 輝点 scatter の輝度閾値(線形 HDR。0 = scatter なし)
		float temporalBlend{ 0.7f };   // far/near 層の時間蓄積(0 = なし)
	};

	/** モーションブラー(同上)。速度は 1 フレーム分の再投影差 × シャッター開放割合。 */
	struct MotionBlurSettings final
	{
		bool enabled{ false };
		float shutterFraction{ 0.5f }; // 0.5 = 180° シャッター
		float maxRadiusPixels{ 20.0f };// ブラー半径上限(px。タイル幅 20 以下)
		uint32_t sampleCount{ 16 };    // 再構成サンプル数(偶数・4..64)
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
		DepthOfFieldSettings depthOfField{};
		MotionBlurSettings motionBlur{};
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
