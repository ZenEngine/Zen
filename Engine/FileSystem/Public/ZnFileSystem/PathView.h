#pragma once
#include <string_view>

namespace zen
{
	using OsStringView = std::basic_string_view<wchar_t>;
	using PathView = OsStringView;
}