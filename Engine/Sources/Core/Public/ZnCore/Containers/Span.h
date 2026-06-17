#pragma once
#include <cstddef>
#include <span>

namespace zen
{
	// エンジン全体で使う非所有の連続ビュー。今は STL の std::span をそのまま採用する。
	// 将来差し替える場合もこの別名に集約しておけば利用側を変えずに済む。
	template<typename T, std::size_t Extent = std::dynamic_extent>
	using Span = std::span<T, Extent>;

	inline constexpr std::size_t DynamicExtent = std::dynamic_extent;
}
