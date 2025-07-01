#pragma once
#include <string_view>

namespace zen
{
	template <class CharT, class Traits = std::char_traits<CharT>>
	using BasicStringView = std::basic_string_view<CharT, Traits>;

	using StringView = std::u8string_view;
	using Utf16StringView = std::u16string_view;
}