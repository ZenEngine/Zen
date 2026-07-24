#pragma once
#include <cstdint>

namespace zen
{
	/**
	* view の表示モード(ユーザー向けの curated セット)。
	* 開発者向けのバッファ可視化(Hi-Z/Meshlet/RT 検証等)はここに入れない — それはグローバル CVar
	* r.DebugView(DebugViewMode)の領分で、非 0 のときは ViewMode より優先される(デバッグが勝つ)。
	*/
	enum class ViewMode : uint8_t
	{
		Lit = 0,
		Unlit,       // 未実装(ライティングバイパスが必要。実装まで Lit として描く)
		BaseColor,
		WorldNormal,
		Roughness,
		Metallic,
		Wireframe,   // 未実装(fillmode 切替パスが必要。実装まで Lit として描く)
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
	};
}
