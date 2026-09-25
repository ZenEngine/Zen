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
	* - horizontalAlignment / verticalAlignment: 中身を 1 つ揃えて置く型(UiButton)が解釈。margin はその中身の外側余白
	*   (ボタン自身の内側余白 = padding ではない。同じ余白を二重に持たない)。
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

		//--- 中身を揃えて置く型(UiButton)が解釈。既定は中央(ボタンの中身の典型)。他の型は読まない。
		ZNPROPERTY()
		UiAlignment horizontalAlignment{ UiAlignment::Center };
		ZNPROPERTY()
		UiAlignment verticalAlignment{ UiAlignment::Center };
	};

	/**
	* 親パネルが子の UiLayoutParams のどのフィールドを読むか(ビット集合)。
	* パネルは UiWidget::GetChildSlotFields で申告する —— 真実は「実際に読んでいる Measure/Arrange」で、
	* 申告はそれと一致させる。エディタはこれで詳細パネルの Slot 欄を親ごとに絞る。
	*/
	enum class UiSlotFields : uint16_t
	{
		None = 0,
		Margin = 1u << 0,
		Anchors = 1u << 1,
		AnchorOffset = 1u << 2,
		CrossAlignment = 1u << 3,
		FlexGrow = 1u << 4,
		GridCell = 1u << 5,	// gridRow / gridColumn / gridRowSpan / gridColumnSpan
		Dock = 1u << 6,
		HorizontalAlignment = 1u << 7,
		VerticalAlignment = 1u << 8,
	};

	[[nodiscard]] constexpr UiSlotFields operator|(const UiSlotFields a, const UiSlotFields b) noexcept
	{
		return static_cast<UiSlotFields>(static_cast<uint16_t>(a) | static_cast<uint16_t>(b));
	}

	[[nodiscard]] constexpr bool HasAnySlotField(const UiSlotFields set, const UiSlotFields fields) noexcept
	{
		return (static_cast<uint16_t>(set) & static_cast<uint16_t>(fields)) != 0;
	}

	/** UiSlotFields のビット → UiLayoutParams のフィールド名(リフレクション名。1 ビットが複数フィールドを持つことがある)。 */
	struct UiSlotFieldName final
	{
		UiSlotFields bit;
		const char8_t* fieldName;
	};

	/** 対応表。名前が UiLayoutParams の ZNPROPERTY と一致することは UiCoreTests が検査する。 */
	inline constexpr UiSlotFieldName kUiSlotFieldNames[]{
		{ UiSlotFields::Margin, u8"margin" },
		{ UiSlotFields::Anchors, u8"anchors" },
		{ UiSlotFields::AnchorOffset, u8"anchorOffset" },
		{ UiSlotFields::CrossAlignment, u8"crossAlignment" },
		{ UiSlotFields::FlexGrow, u8"flexGrow" },
		{ UiSlotFields::GridCell, u8"gridRow" },
		{ UiSlotFields::GridCell, u8"gridColumn" },
		{ UiSlotFields::GridCell, u8"gridRowSpan" },
		{ UiSlotFields::GridCell, u8"gridColumnSpan" },
		{ UiSlotFields::Dock, u8"dock" },
		{ UiSlotFields::HorizontalAlignment, u8"horizontalAlignment" },
		{ UiSlotFields::VerticalAlignment, u8"verticalAlignment" },
	};

	/** データ(マークアップ)から受け取れる子の数に上限が無いことを表す値。 */
	inline constexpr uint32_t kUiUnlimitedChildren{ (std::numeric_limits<uint32_t>::max)() };	// 括弧 = Windows.h の max マクロ除け
}
