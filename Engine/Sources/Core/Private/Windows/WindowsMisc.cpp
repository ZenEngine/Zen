#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/Strings/StringCast.h>

#include <Windows.h>
#include <werapi.h>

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

	void WindowsMisc::SuppressErrorDialogs() noexcept
	{
		// DLL/ドライブ不在のハードエラー窓と、未処理例外の「動作を停止しました」窓を出さない(既存ビットは残す)。
		::SetErrorMode(::GetErrorMode() | SEM_FAILCRITICALERRORS | SEM_NOGPFAULTERRORBOX | SEM_NOOPENFILEERRORBOX);
		// __fastfail 等 SetErrorMode を通らない経路でも WER に UI を出させない。
		::WerSetFlags(WER_FAULT_REPORTING_NO_UI);
	}

	uint64_t WindowsMisc::CurrentThreadId() noexcept
	{
		return ::GetCurrentThreadId();
	}

	bool WindowsMisc::SetCurrentThreadAffinity(const uint32_t workerIndex, const uint32_t workerCount) noexcept
	{
		DWORD_PTR processMask{ 0 };
		DWORD_PTR systemMask{ 0 };
		if (::GetProcessAffinityMask(::GetCurrentProcess(), &processMask, &systemMask) == FALSE || processMask == 0)
		{
			return false;
		}

		uint32_t availableCpuCount{ 0 };
		for (uint32_t bit{ 0 }; bit < static_cast<uint32_t>(sizeof(DWORD_PTR) * 8); ++bit)
		{
			if ((processMask & (DWORD_PTR{ 1 } << bit)) != 0)
			{
				++availableCpuCount;
			}
		}
		if (availableCpuCount == 0)
		{
			return false;
		}

		const uint32_t normalizedWorkerCount{ workerCount != 0 ? workerCount : 1 };
		const uint32_t targetOrdinal{ workerIndex % (std::min)(normalizedWorkerCount, availableCpuCount) };
		uint32_t ordinal{ 0 };
		for (uint32_t bit{ 0 }; bit < static_cast<uint32_t>(sizeof(DWORD_PTR) * 8); ++bit)
		{
			const DWORD_PTR mask{ DWORD_PTR{ 1 } << bit };
			if ((processMask & mask) == 0)
			{
				continue;
			}
			if (ordinal == targetOrdinal)
			{
				return ::SetThreadAffinityMask(::GetCurrentThread(), mask) != 0;
			}
			++ordinal;
		}
		return false;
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
