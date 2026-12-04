#pragma once
#include <ZnRenderCore/RenderCoreApi.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>

namespace zen
{
	/**
	* ビューポート右上のワールド座標軸ナビの 2D レイアウト。
	* 描画(ViewAxesPass)とヒットテスト(viewport client の軸クリック/オービット)の**単一の真実**:
	* 双方が ComputeViewAxesLayout の結果を使うことで、見えている円とクリックできる円が常に一致する。
	*/
	struct ViewAxesLayout final
	{
		struct Circle final
		{
			float x{ 0.0f };         // 円中心(スクリーン px)
			float y{ 0.0f };
			float zToViewer{ 0.0f }; // +1 = 視点側 / -1 = 画面奥(描画順と減光・ヒットの最前面判定の鍵)
			uint8_t axis{ 0 };       // 0..2 = +X/+Y/+Z、3..5 = -X/-Y/-Z
		};
		Circle circles[6]{};
		uint32_t circleCount{ 0 };
		float centerX{ 0.0f }; // ウィジェット中心(スクリーン px)
		float centerY{ 0.0f };
		bool valid{ false };   // false = viewport が極小(表示・ヒットとも無効)
	};

	// レイアウト定数(スクリーン物理 px)。描画とヒットの双方が参照する。
	inline constexpr float kViewAxesMarginPx{ 14.0f };      // ビューポート右上からの余白
	inline constexpr float kViewAxesOuterRadiusPx{ 40.0f }; // ウィジェット全体の半径
	inline constexpr float kViewAxesCircleRadiusPx{ 8.5f }; // 各軸端の円の半径
	inline constexpr float kViewAxesLineWidthPx{ 1.6f };    // 軸線の太さ

	/** ヒットテストの結果値(HitTestViewAxes)。0..5 = 軸円(Circle::axis)。 */
	inline constexpr int32_t kViewAxesHitNone{ -1 };   // ウィジェット外
	inline constexpr int32_t kViewAxesHitWidget{ 6 };  // ウィジェット内だが円の上ではない(ドラッグオービット領域)

	/**
	* ワールド軸のビュー空間像(axisInView[i] = worldToView 回転部 × 単位軸 i。カメラは右手系 -Z 前方
	* = z > 0 が視点側)から 6 方向の円配置を計算する。viewport が極小なら valid=false。
	*/
	[[nodiscard]] ZNRENDERCORE_API ViewAxesLayout ComputeViewAxesLayout(
		const Vector3f axisInView[3], float viewportWidth, float viewportHeight);

	/**
	* スクリーン px 位置のヒット判定。円は最前面(zToViewer 最大)優先。
	* 戻り値: 0..5 = 軸(Circle::axis)/ kViewAxesHitWidget = ウィジェット内 / kViewAxesHitNone = 外。
	*/
	[[nodiscard]] ZNRENDERCORE_API int32_t HitTestViewAxes(const ViewAxesLayout& layout, float x, float y);

	//--- ホバー共有(viewId = RenderView::GetViewId() = ViewportId.raw)。
	//    書き手 = viewport client(入力)、読み手 = ViewAxesPass(強調表示)。
	//    TransformGizmo と同じ単一スレッド前提(入力と描画パス構築は同一スレッド)。
	ZNRENDERCORE_API void SetViewAxesHover(uint64_t viewId, int32_t hover);
	[[nodiscard]] ZNRENDERCORE_API int32_t GetViewAxesHover(uint64_t viewId);
}
