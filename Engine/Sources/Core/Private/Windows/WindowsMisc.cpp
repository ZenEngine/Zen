#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Strings/StringCast.h>

#include <Windows.h>

#include <algorithm>
#include <cstring>
#include <limits>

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

	uint64_t WindowsMisc::CurrentThreadId() noexcept
	{
		return ::GetCurrentThreadId();
	}

	void WindowsMisc::LogToDebugger(std::u8string_view utf8Message) noexcept
	{
		// OutputDebugStringAは内部でACP→UTF-16変換するため日本語が化けうる。
		// UTF-8を明示的にUTF-16へ変換し、OutputDebugStringWへ直接渡す。
		const TStringCast<wchar_t> wide{ StrCast<wchar_t>(utf8Message) };
		::OutputDebugStringW(wide.Get());
	}

	void WindowsMisc::LowLevelOutputDebugString(std::u8string_view message) noexcept
	{
		const char* const text{ reinterpret_cast<const char*>(message.data()) };
		const DWORD length{
			static_cast<DWORD>(
				(std::min)(message.size(), static_cast<size_t>((std::numeric_limits<DWORD>::max)()))) };
		DWORD written{ 0 };
		::WriteFile(::GetStdHandle(STD_ERROR_HANDLE), text, length, &written, nullptr);

		char debugText[2048]{};
		const size_t debugLength{ (std::min)(message.size(), sizeof(debugText) - 1) };
		std::memcpy(debugText, text, debugLength);
		debugText[debugLength] = '\0';
		::OutputDebugStringA(debugText);
	}
}
