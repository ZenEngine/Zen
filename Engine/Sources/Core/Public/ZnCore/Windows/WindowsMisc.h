#pragma once

#include <ZnCore/CoreApi.h>

#include <cstdint>
#include <string_view>

namespace zen
{
	class ZNCORE_API WindowsMisc final
	{
	public:
		[[nodiscard]] static bool IsDebuggerPresent() noexcept;
		static void DebugBreak() noexcept;

		// 無人実行(EnableUnattendedMode)用。OS 由来のモーダル窓(ハードエラー・GPF・WER)をプロセス全体で止める。
		static void SuppressErrorDialogs() noexcept;

		// OS thread id for diagnostics and logging.
		[[nodiscard]] static uint64_t CurrentThreadId() noexcept;

		// Pins the calling thread to a CPU selected from workerIndex. Returns false when the OS rejects the mask.
		[[nodiscard]] static bool SetCurrentThreadAffinity(uint32_t workerIndex, uint32_t workerCount) noexcept;

		static void LogToDebugger(std::u8string_view utf8Message) noexcept;
		static void LowLevelOutputDebugString(std::u8string_view message) noexcept;
	};

	using PlatformMisc = WindowsMisc;
}
