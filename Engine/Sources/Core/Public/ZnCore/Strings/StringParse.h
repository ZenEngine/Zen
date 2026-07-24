#pragma once
#include <ZnCore/Strings/String.h> // StringView / AsChar

#include <charconv>
#include <concepts>

namespace zen
{
	/**
	* コンソール引数などの数値パースの正典(std::from_chars の StringView ラッパ)。
	* ローカルに from_chars ラッパを再定義しない(EngineLoop / PreviewSessionSubsystem に散っていたものを集約)。
	* ロケール非依存・例外なし。全消費は要求しない(from_chars 準拠=先頭からの最長一致)。
	*/

	/** 整数のパース。失敗(非数値/空/範囲外)で false(outValue は不変)。base は 10/16 など。 */
	template<std::integral T>
	[[nodiscard]] inline bool TryParse(StringView text, T& outValue, int base = 10) noexcept
	{
		const char* first{ AsChar(text.data()) };
		T parsed{};
		const auto result{ std::from_chars(first, first + text.size(), parsed, base) };
		if (result.ec != std::errc{})
		{
			return false;
		}
		outValue = parsed;
		return true;
	}

	/** 浮動小数のパース。失敗で false(outValue は不変)。 */
	[[nodiscard]] inline bool TryParse(StringView text, float& outValue) noexcept
	{
		const char* first{ AsChar(text.data()) };
		float parsed{};
		const auto result{ std::from_chars(first, first + text.size(), parsed) };
		if (result.ec != std::errc{})
		{
			return false;
		}
		outValue = parsed;
		return true;
	}

	/** 浮動小数のパース(失敗時は fallback)。省略可能なコンソール引数の定番形。 */
	[[nodiscard]] inline float ParseFloatOr(StringView text, float fallback) noexcept
	{
		float value{ fallback };
		(void)TryParse(text, value);
		return value;
	}
}
