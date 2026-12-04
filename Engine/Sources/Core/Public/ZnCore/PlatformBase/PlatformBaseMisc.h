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

		// Generic platforms have no OS-level modal error UI to suppress.
		static void SuppressErrorDialogs() noexcept
		{
		}

		// Generic platforms leave crashes to the OS default.
		static void InstallCrashHandler() noexcept
		{
		}

		// Generic platforms write no crash dumps.
		static void SetCrashDumpDirectory([[maybe_unused]] const wchar_t* directory) noexcept
		{
		}

		// Generic platforms do not expose the process command line here.
		[[nodiscard]] static bool FindCommandLineOption([[maybe_unused]] const wchar_t* name, wchar_t* outValue,
			size_t valueCapacity) noexcept
		{
			if (outValue != nullptr && valueCapacity > 0)
			{
				outValue[0] = L'\0';
			}
			return false;
		}

		// Generic platforms do not enumerate the process arguments here (CommandLine::ParseProcess falls back to argv).
		using CommandLineArgumentVisitor = void (*)(void* context, std::u8string_view argument);
		[[nodiscard]] static bool EnumerateCommandLineArguments([[maybe_unused]] CommandLineArgumentVisitor visitor,
			[[maybe_unused]] void* context)
		{
			return false;
		}

		// Stable diagnostic id for the calling thread. Generic platforms use a hashed std::thread::id.
		[[nodiscard]] static uint64_t CurrentThreadId() noexcept
		{
			return static_cast<uint64_t>(std::hash<std::thread::id>{}(std::this_thread::get_id()));
		}

		// Generic fallback does not pin threads. Platform implementations can opt in.
		[[nodiscard]] static bool SetCurrentThreadAffinity([[maybe_unused]] uint32_t workerIndex, [[maybe_unused]] uint32_t workerCount) noexcept
		{
			return false;
		}

		// 端末は UTF-8 前提なのでそのまま書く。
		static void WriteToStdErr(std::u8string_view utf8Text) noexcept
		{
			std::fwrite(utf8Text.data(), 1, utf8Text.size(), stderr);
		}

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
