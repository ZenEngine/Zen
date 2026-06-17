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

		/** 呼び出し元スレッドのOSスレッドID。ログ等の識別用。 */
		[[nodiscard]] static uint64_t CurrentThreadId() noexcept;

		/** UTF-8メッセージをデバッガ出力へ送る(OutputDebugStringW)。非Windowsでは何もしない。 */
		static void LogToDebugger(std::u8string_view utf8Message) noexcept;
		static void LowLevelOutputDebugString(std::u8string_view message) noexcept;
	};

	using PlatformMisc = WindowsMisc;
}
