#pragma once

namespace zen::detail
{
	class PlatformBaseMisc
	{
	public:
		[[nodiscard]] static bool IsDebuggerPresent() noexcept
		{
			return false;
		}

		static void DebugBreak() noexcept
		{
#if defined(__clang__) || defined(__GNUC__)
			__builtin_trap();
#else
#error Unsupported compiler.
#endif
		}
	};
}
