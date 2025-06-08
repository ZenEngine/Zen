#pragma once
#include <string_view>

#define OsText(x) L##x

namespace zen
{
	using OsStringView = std::basic_string_view<wchar_t>;
	using PathView = OsStringView;
}