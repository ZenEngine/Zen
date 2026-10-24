#include <ZnRenderCore/ViewAxesWidget.h>
#include <ZnCore/Containers/Array.h>
#include <cmath>

namespace zen
{
	namespace
	{
		/** ホバー共有の 1 エントリ(viewId → ホバー値)。viewport 数は高々数個なので線形配列で足りる。 */
		struct HoverEntry final
		{
			uint64_t viewId{ 0 };
			int32_t hover{ kViewAxesHitNone };
		};
		TArray<HoverEntry> g_hoverEntries{};
	}

	ViewAxesLayout ComputeViewAxesLayout(const Vector3f axisInView[3], const float viewportWidth,
		const float viewportHeight)
	{
		ViewAxesLayout layout{};
		if (viewportWidth < kViewAxesOuterRadiusPx * 4.0f || viewportHeight < kViewAxesOuterRadiusPx * 4.0f)
		{
			return layout; // 極小 viewport(サムネイル等の保険)には出さない=掴めない
		}
		layout.valid = true;
		layout.centerX = viewportWidth - kViewAxesMarginPx - kViewAxesOuterRadiusPx;
		layout.centerY = kViewAxesMarginPx + kViewAxesOuterRadiusPx;
		const float lineRadius{ kViewAxesOuterRadiusPx - kViewAxesCircleRadiusPx - 2.0f };

		// @thirdparty Begin - Godot
		// 軸の 2D 配置・奥行きの方式は Godot Engine の ViewportRotationControl
		// (editor/plugins/node_3d_editor_plugin.cpp)を基に移植した。
		// Copyright (c) 2014-present Godot Engine contributors (see AUTHORS.md).
		// Copyright (c) 2007-2014 Juan Linietsky, Ariel Manzur.
		// MIT License — 再頒布時は上記著作権表示と許諾文の保持が必要。全文: https://godotengine.org/license
		for (uint32_t i{ 0 }; i < 3; ++i)
		{
			const Vector3f& axis3d{ axisInView[i] };
			const float vx{ axis3d.GetX() * lineRadius };
			const float vy{ -axis3d.GetY() * lineRadius }; // ビュー y 上向き → スクリーン y 下向き
			if (std::abs(axis3d.GetZ()) <= 0.9999f)
			{
				layout.circles[layout.circleCount++] = ViewAxesLayout::Circle{
					layout.centerX + vx, layout.centerY + vy, axis3d.GetZ(), static_cast<uint8_t>(i) };
				layout.circles[layout.circleCount++] = ViewAxesLayout::Circle{
					layout.centerX - vx, layout.centerY - vy, -axis3d.GetZ(), static_cast<uint8_t>(i + 3) };
			}
			else
			{
				// カメラが軸と一直線: 手前側の 1 個だけを中心に置く。
				layout.circles[layout.circleCount++] = ViewAxesLayout::Circle{ layout.centerX, layout.centerY,
					1.0f, static_cast<uint8_t>(i + (axis3d.GetZ() > 0.0f ? 0u : 3u)) };
			}
		}
		// @thirdparty End - Godot
		return layout;
	}

	int32_t HitTestViewAxes(const ViewAxesLayout& layout, const float x, const float y)
	{
		if (!layout.valid)
		{
			return kViewAxesHitNone;
		}
		// 円は最前面(zToViewer 最大)優先 = 重なりでは描画で手前に見える方が勝つ。
		int32_t hit{ kViewAxesHitNone };
		float hitZ{ -2.0f };
		for (uint32_t i{ 0 }; i < layout.circleCount; ++i)
		{
			const ViewAxesLayout::Circle& circle{ layout.circles[i] };
			const float dx{ x - circle.x };
			const float dy{ y - circle.y };
			if (dx * dx + dy * dy <= kViewAxesCircleRadiusPx * kViewAxesCircleRadiusPx && circle.zToViewer > hitZ)
			{
				hit = static_cast<int32_t>(circle.axis);
				hitZ = circle.zToViewer;
			}
		}
		if (hit != kViewAxesHitNone)
		{
			return hit;
		}
		const float dx{ x - layout.centerX };
		const float dy{ y - layout.centerY };
		const float widgetRadius{ kViewAxesOuterRadiusPx + kViewAxesCircleRadiusPx };
		return (dx * dx + dy * dy <= widgetRadius * widgetRadius) ? kViewAxesHitWidget : kViewAxesHitNone;
	}

	void SetViewAxesHover(const uint64_t viewId, const int32_t hover)
	{
		for (HoverEntry& entry : g_hoverEntries)
		{
			if (entry.viewId == viewId)
			{
				entry.hover = hover;
				return;
			}
		}
		g_hoverEntries.Add(HoverEntry{ viewId, hover });
	}

	int32_t GetViewAxesHover(const uint64_t viewId)
	{
		for (const HoverEntry& entry : g_hoverEntries)
		{
			if (entry.viewId == viewId)
			{
				return entry.hover;
			}
		}
		return kViewAxesHitNone;
	}
}
