#include <ZnCore/Windows/WindowsMisc.h>

#include <Windows.h>

namespace zen
{
	bool WindowsMisc::IsDebuggerPresent() noexcept
	{
		return ::IsDebuggerPresent() != FALSE;
	}

	void WindowsMisc::DebugBreak() noexcept
	{
		__debugbreak();
	}
}
