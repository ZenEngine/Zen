#pragma once

namespace zen
{
	class WindowsMisc final
	{
	public:
		[[nodiscard]] static bool IsDebuggerPresent() noexcept;
		static void DebugBreak() noexcept;
	};

	using PlatformMisc = WindowsMisc;
}
