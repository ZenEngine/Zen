#pragma once

#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>

namespace zen
{
	// パスはUTF-8(char8_t)の独自文字列型。エンコーディングを型で保証する。
	// std::filesystem::pathには依存せず、下のPathOpsヘルパを使うこと。
	// OS/CのファイルAPIへ渡す境界ではStrCastでwchar_t等へ明示変換する。
	using Path = Utf8String;
	using PathView = Utf8StringView;

	namespace PathOps
	{
		[[nodiscard]] Path Normalize(PathView path);
		[[nodiscard]] Path Combine(PathView left, PathView right);

		template<typename... RemainingPaths>
		[[nodiscard]] Path Combine(
			PathView first,
			PathView second,
			PathView third,
			const RemainingPaths&... remaining)
		{
			Path result{ Combine(first, second) };
			result = Combine(result, third);
			((result = Combine(result, PathView{ remaining })), ...);
			return result;
		}

		[[nodiscard]] Path Parent(PathView path);
		[[nodiscard]] Path Filename(PathView path);
		[[nodiscard]] bool IsAbsolute(PathView path);
	}
}
