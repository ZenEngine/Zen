#pragma once

#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* UIの余白/枠の太さ(論理px)。レイアウトのMargin/Padding、9-sliceの分割幅に使う。
	*/
	ZNSTRUCT()
	struct UiMargin final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		float left{ 0.0f };
		ZNPROPERTY()
		float top{ 0.0f };
		ZNPROPERTY()
		float right{ 0.0f };
		ZNPROPERTY()
		float bottom{ 0.0f };

		constexpr UiMargin() noexcept = default;

		explicit constexpr UiMargin(const float uniform) noexcept
			: left{ uniform }
			, top{ uniform }
			, right{ uniform }
			, bottom{ uniform }
		{
		}

		constexpr UiMargin(const float left, const float top, const float right, const float bottom) noexcept
			: left{ left }
			, top{ top }
			, right{ right }
			, bottom{ bottom }
		{
		}

		[[nodiscard]] constexpr float Horizontal() const noexcept { return left + right; }
		[[nodiscard]] constexpr float Vertical() const noexcept { return top + bottom; }

		[[nodiscard]] constexpr bool operator==(const UiMargin& other) const noexcept = default;
	};

	/**
	* 軸方向の矩形(左上原点・論理px)。UIのレイアウト/ヒットテスト/描画の共通型。
	* Contains は半開区間 [Left, Right) × [Top, Bottom)(隣接する矩形が同じ点を二重ヒットしない)。
	*/
	struct UiRect final
	{
		Vector2f position{};	// 左上
		Vector2f size{};

		constexpr UiRect() noexcept = default;

		constexpr UiRect(const Vector2f position, const Vector2f size) noexcept
			: position{ position }
			, size{ size }
		{
		}

		constexpr UiRect(const float x, const float y, const float width, const float height) noexcept
			: position{ x, y }
			, size{ width, height }
		{
		}

		[[nodiscard]] static constexpr UiRect FromMinMax(const Vector2f min, const Vector2f max) noexcept
		{
			return UiRect{ min, max - min };
		}

		[[nodiscard]] constexpr float Left() const noexcept { return position.GetX(); }
		[[nodiscard]] constexpr float Top() const noexcept { return position.GetY(); }
		[[nodiscard]] constexpr float Right() const noexcept { return position.GetX() + size.GetX(); }
		[[nodiscard]] constexpr float Bottom() const noexcept { return position.GetY() + size.GetY(); }
		[[nodiscard]] constexpr float Width() const noexcept { return size.GetX(); }
		[[nodiscard]] constexpr float Height() const noexcept { return size.GetY(); }
		[[nodiscard]] constexpr Vector2f Center() const noexcept { return position + size * 0.5f; }

		/** 幅・高さのどちらかが0以下(描画・ヒット対象にならない)。 */
		[[nodiscard]] constexpr bool IsEmpty() const noexcept
		{
			return size.GetX() <= 0.0f || size.GetY() <= 0.0f;
		}

		[[nodiscard]] constexpr bool Contains(const Vector2f point) const noexcept
		{
			return point.GetX() >= Left() && point.GetX() < Right()
				&& point.GetY() >= Top() && point.GetY() < Bottom();
		}

		[[nodiscard]] constexpr bool Overlaps(const UiRect& other) const noexcept
		{
			return Left() < other.Right() && Right() > other.Left()
				&& Top() < other.Bottom() && Bottom() > other.Top();
		}

		/** 共通部分。重なりが無ければ IsEmpty な矩形を返す(サイズは0にクランプ)。 */
		[[nodiscard]] constexpr UiRect Intersect(const UiRect& other) const noexcept
		{
			const float left{ Left() > other.Left() ? Left() : other.Left() };
			const float top{ Top() > other.Top() ? Top() : other.Top() };
			const float right{ Right() < other.Right() ? Right() : other.Right() };
			const float bottom{ Bottom() < other.Bottom() ? Bottom() : other.Bottom() };
			return UiRect{
				Vector2f{ left, top },
				Vector2f{ right > left ? right - left : 0.0f, bottom > top ? bottom - top : 0.0f } };
		}

		/** margin ぶん内側に縮めた矩形(サイズは0にクランプ)。 */
		[[nodiscard]] constexpr UiRect Deflate(const UiMargin& margin) const noexcept
		{
			const float width{ size.GetX() - margin.Horizontal() };
			const float height{ size.GetY() - margin.Vertical() };
			return UiRect{
				Vector2f{ position.GetX() + margin.left, position.GetY() + margin.top },
				Vector2f{ width > 0.0f ? width : 0.0f, height > 0.0f ? height : 0.0f } };
		}

		[[nodiscard]] constexpr UiRect Offset(const Vector2f delta) const noexcept
		{
			return UiRect{ position + delta, size };
		}

		[[nodiscard]] constexpr bool operator==(const UiRect& other) const noexcept
		{
			return position == other.position && size == other.size;
		}
	};

	/**
	* 子要素の軸方向の揃え(パネルが交差軸で解釈する)。Stretch は親の与えた幅/高さいっぱいに広げる。
	*/
	ZNENUM()
	enum class UiAlignment : uint8_t
	{
		Start,
		Center,
		End,
		Stretch,
	};

	/** Canvas系配置の代表アンカー。 */
	ZNENUM()
	enum class UiAnchorPreset : uint8_t
	{
		TopLeft,
		TopCenter,
		TopRight,
		CenterLeft,
		Center,
		CenterRight,
		BottomLeft,
		BottomCenter,
		BottomRight,
		Fill,
	};

	/**
	* 正規化アンカー(親矩形に対する 0..1)。min==max なら点アンカー(サイズは子のdesired)、
	* min!=max なら領域アンカー(子は領域いっぱいに広がる)。
	*/
	ZNSTRUCT()
	struct UiAnchors final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		Vector2f min{};
		ZNPROPERTY()
		Vector2f max{};

		[[nodiscard]] static constexpr UiAnchors FromPreset(const UiAnchorPreset preset) noexcept
		{
			switch (preset)
			{
			case UiAnchorPreset::TopLeft:      return UiAnchors{ Vector2f{ 0.0f, 0.0f }, Vector2f{ 0.0f, 0.0f } };
			case UiAnchorPreset::TopCenter:    return UiAnchors{ Vector2f{ 0.5f, 0.0f }, Vector2f{ 0.5f, 0.0f } };
			case UiAnchorPreset::TopRight:     return UiAnchors{ Vector2f{ 1.0f, 0.0f }, Vector2f{ 1.0f, 0.0f } };
			case UiAnchorPreset::CenterLeft:   return UiAnchors{ Vector2f{ 0.0f, 0.5f }, Vector2f{ 0.0f, 0.5f } };
			case UiAnchorPreset::Center:       return UiAnchors{ Vector2f{ 0.5f, 0.5f }, Vector2f{ 0.5f, 0.5f } };
			case UiAnchorPreset::CenterRight:  return UiAnchors{ Vector2f{ 1.0f, 0.5f }, Vector2f{ 1.0f, 0.5f } };
			case UiAnchorPreset::BottomLeft:   return UiAnchors{ Vector2f{ 0.0f, 1.0f }, Vector2f{ 0.0f, 1.0f } };
			case UiAnchorPreset::BottomCenter: return UiAnchors{ Vector2f{ 0.5f, 1.0f }, Vector2f{ 0.5f, 1.0f } };
			case UiAnchorPreset::BottomRight:  return UiAnchors{ Vector2f{ 1.0f, 1.0f }, Vector2f{ 1.0f, 1.0f } };
			case UiAnchorPreset::Fill:         return UiAnchors{ Vector2f{ 0.0f, 0.0f }, Vector2f{ 1.0f, 1.0f } };
			}
			return UiAnchors{};
		}

		/** 点アンカー(min==max)か。 */
		[[nodiscard]] constexpr bool IsPoint() const noexcept { return min == max; }

		[[nodiscard]] constexpr bool operator==(const UiAnchors& other) const noexcept
		{
			return min == other.min && max == other.max;
		}
	};
}
