#pragma once

#include <cstdint>

namespace zen::ui
{
	/**
	* UIの色(リニア空間・float RGBA)。UiCore は RHI に依存しないため独自型で持ち、
	* 描画統合層(Ui)が頂点カラー等へ変換する。
	*/
	struct UiColor final
	{
		float r{ 1.0f };
		float g{ 1.0f };
		float b{ 1.0f };
		float a{ 1.0f };

		constexpr UiColor() noexcept = default;

		constexpr UiColor(const float r, const float g, const float b, const float a = 1.0f) noexcept
			: r{ r }
			, g{ g }
			, b{ b }
			, a{ a }
		{
		}

		/** RGBA 各8bitへパック(R が最下位バイト)。DrawList の頂点カラー用。 */
		[[nodiscard]] constexpr uint32_t ToRgba8() const noexcept
		{
			const auto pack{ [](const float value) noexcept -> uint32_t
			{
				const float clamped{ value < 0.0f ? 0.0f : (value > 1.0f ? 1.0f : value) };
				return static_cast<uint32_t>(clamped * 255.0f + 0.5f);
			} };
			return pack(r) | (pack(g) << 8) | (pack(b) << 16) | (pack(a) << 24);
		}

		[[nodiscard]] constexpr bool operator==(const UiColor& other) const noexcept = default;

		static const UiColor White;
		static const UiColor Black;
		static const UiColor Transparent;
	};

	inline constexpr UiColor UiColor::White{ 1.0f, 1.0f, 1.0f, 1.0f };
	inline constexpr UiColor UiColor::Black{ 0.0f, 0.0f, 0.0f, 1.0f };
	inline constexpr UiColor UiColor::Transparent{ 0.0f, 0.0f, 0.0f, 0.0f };
}
