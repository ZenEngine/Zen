#pragma once

#include <ZnCore/Strings/String.h>

namespace zen
{
	// Path is intentionally an engine alias while path ownership and encoding rules settle.
	// Callers should use the helpers below instead of depending on std::filesystem::path.
	using Path = String;
	using PathView = StringView;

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
