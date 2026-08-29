#pragma once

#include <ZnUiCore/Geometry/UiGeometry.h>

#include <cstdint>
#include <limits>

namespace zen::ui
{
	/** 「制約なし」を表す軸サイズ(measure の max に使う)。 */
	inline constexpr float kUiUnbounded{ std::numeric_limits<float>::infinity() };

	/**
	* measure の入力(親が子へ渡す許容サイズ範囲)。
	* max が kUiUnbounded の軸は「好きなだけ大きくてよい」(Stack の主軸など)。
	* min == max なら tight(子は正確にそのサイズになる)。
	*/
	struct UiConstraints final
	{
		Vector2f min{};
		Vector2f max{ kUiUnbounded, kUiUnbounded };

		[[nodiscard]] static constexpr UiConstraints Tight(const Vector2f size) noexcept
		{
			return UiConstraints{ size, size };
		}

		[[nodiscard]] static constexpr UiConstraints Loose(const Vector2f size) noexcept
		{
			return UiConstraints{ Vector2f{}, size };
		}

		[[nodiscard]] constexpr Vector2f Clamp(const Vector2f size) const noexcept
		{
			float x{ size.GetX() };
			float y{ size.GetY() };
			x = x < min.GetX() ? min.GetX() : x;
			y = y < min.GetY() ? min.GetY() : y;
			x = x > max.GetX() ? max.GetX() : x;
			y = y > max.GetY() ? max.GetY() : y;
			return Vector2f{ x, y };
		}

		[[nodiscard]] constexpr bool HasBoundedWidth() const noexcept { return max.GetX() != kUiUnbounded; }
		[[nodiscard]] constexpr bool HasBoundedHeight() const noexcept { return max.GetY() != kUiUnbounded; }

		[[nodiscard]] constexpr bool operator==(const UiConstraints& other) const noexcept
		{
			return min == other.min && max == other.max;
		}
	};

	/** Stack系パネルの主軸方向。 */
	ZNENUM()
	enum class UiStackDirection : uint8_t
	{
		Vertical,
		Horizontal,
	};

	/** UiDockPanel での子の張り付き先。 */
	ZNENUM()
	enum class UiDock : uint8_t
	{
		Left,
		Top,
		Right,
		Bottom,
	};

	/**
	* 親パネルが解釈する子の配置パラメータ(POD)。子ウィジェット自身が保持する
	* (独立した Slot オブジェクトは作らない)。
	*
	* - margin: 全パネル共通。
	* - anchors / anchorOffset: UiOverlay(アンカー配置)が解釈。
	* - crossAlignment / flexGrow: UiStackPanel(交差軸の揃え / 主軸の余白分配)が解釈。
	*/
	ZNSTRUCT()
	struct UiLayoutParams final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		UiMargin margin{};
		ZNPROPERTY()
		UiAnchors anchors{};	// 既定 = TopLeft(0,0)
		ZNPROPERTY()
		Vector2f anchorOffset{};
		ZNPROPERTY()
		UiAlignment crossAlignment{ UiAlignment::Start };
		ZNPROPERTY()
		float flexGrow{ 0.0f };

		//--- UiGrid が解釈(セル位置とスパン)
		ZNPROPERTY()
		uint16_t gridRow{ 0 };
		ZNPROPERTY()
		uint16_t gridColumn{ 0 };
		ZNPROPERTY()
		uint16_t gridRowSpan{ 1 };
		ZNPROPERTY()
		uint16_t gridColumnSpan{ 1 };

		//--- UiDockPanel が解釈
		ZNPROPERTY()
		UiDock dock{ UiDock::Left };
	};
}
