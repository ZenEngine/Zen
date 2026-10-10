#pragma once

#include <ZnCore/CoreApi.h>

#include <cstddef>
#include <string_view>

namespace zen
{
	/**
	* 厳格な UTF-8 検証。overlong・不正な継続バイト・途中で切れた並び・サロゲート(U+D800..DFFF)・U+10FFFF 超えを拒否する。
	* 空は有効。C# の `new UTF8Encoding(false, throwOnInvalidBytes: true)` と同じ判定(ZTFS の名前・ZPRB の文字列で両言語を揃える)。
	*/
	[[nodiscard]] ZNCORE_API bool IsValidUtf8(const std::byte* data, size_t size) noexcept;

	[[nodiscard]] inline bool IsValidUtf8(std::u8string_view text) noexcept
	{
		return IsValidUtf8(reinterpret_cast<const std::byte*>(text.data()), text.size());
	}
}
