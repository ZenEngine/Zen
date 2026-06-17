#pragma once

#include <cstdint>
#include <cstdio>
#include <functional>
#include <string_view>
#include <thread>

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

		/** 呼び出し元スレッドの識別子。OS の TID が取れない汎用版では std::thread::id をハッシュした安定値を返す。 */
		[[nodiscard]] static uint64_t CurrentThreadId() noexcept
		{
			return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
		}

		/** UTF-8 メッセージをデバッガ出力へ。汎用版は標準エラーへ書く。 */
		static void LogToDebugger(std::u8string_view utf8Message) noexcept
		{
			std::fwrite(utf8Message.data(), 1, utf8Message.size(), stderr);
		}

		static void LowLevelOutputDebugString(std::u8string_view message) noexcept
		{
			std::fwrite(message.data(), 1, message.size(), stderr);
		}
	};
}
