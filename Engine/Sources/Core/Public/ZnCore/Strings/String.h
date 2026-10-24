#pragma once
#include <ZnCore/Containers/String.h>
#include <ZnCore/Containers/StringView.h>

namespace zen
{
	// エンジン全体で使う文字列型。エンコーディングはUTF-8(char8_t)を型で保証する。
	// 読み取りはStringView、所有はStringを使う。OS/CのAPI境界ではStrCastで明示変換すること。
	using String = Utf8String;        // TString<char8_t>
	using StringView = Utf8StringView; // TStringView<char8_t>

	// char(UTF-8前提)と char8_t の橋渡し。UTF-8バイト列は同一なので reinterpret で見方を変えるだけ。
	// const char* を返す/取るC・サードパーティAPI境界で、reinterpret_castを散らさず意図を明示するためのヘルパ。
	[[nodiscard]] inline StringView AsUtf8(const char* ascii) noexcept
	{
		return ascii ? StringView{ reinterpret_cast<const char8_t*>(ascii) } : StringView{};
	}
	[[nodiscard]] inline StringView AsUtf8(const char* data, size_t size) noexcept
	{
		return StringView{ reinterpret_cast<const char8_t*>(data), size };
	}
	/** null終端のchar8_t列(String::c_str()等)を const char* として見る。 */
	[[nodiscard]] inline const char* AsChar(const char8_t* utf8) noexcept
	{
		return reinterpret_cast<const char*>(utf8);
	}
}
