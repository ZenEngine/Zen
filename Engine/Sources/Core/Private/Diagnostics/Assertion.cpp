#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/AssertionMacros.h>

#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Hal/PlatformStackWalk.h>
#include <ZnCore/Logging/Log.h>

#include <algorithm>
#include <atomic>
#include <cstdarg>
#include <cstdint>
#include <cstdio>
#include <cstdlib>
#include <cstring>
#include <functional>
#include <source_location>
#include <thread>

namespace zen
{
	namespace
	{
		ZEN_DECLARE_LOG_CATEGORY_EXTERN(LogAssertion, Info, All);
		ZEN_DEFINE_LOG_CATEGORY(LogAssertion);

		std::atomic<AssertionHandler> GAssertionHandler{ nullptr };
		thread_local bool GIsReportingAssertion{ false };
		constexpr std::size_t EnsureSiteCapacity = 256;
		std::atomic<unsigned long long> GReportedEnsureSites[EnsureSiteCapacity]{};

		[[nodiscard]] unsigned long long HashEnsureSite(const std::source_location location)
		{
			unsigned long long hash = 14695981039346656037ull;
			for (const char* character = location.file_name(); *character; ++character)
			{
				hash ^= static_cast<unsigned char>(*character);
				hash *= 1099511628211ull;
			}
			hash ^= location.line();
			hash *= 1099511628211ull;
			hash ^= location.column();
			return hash == 0 ? 1 : hash;
		}

		constexpr uint32_t MaxCallstackFrames{ 48 };

		/**
		 * 取得済みフレームを 1 行 1 フレームの文字列へ解決する(失敗で止まるときだけ呼ぶ。プロセスは健全な前提)。
		 * 解決できないフレームも module+offset で残す(後から PDB で引けるように)。main 系より外側は出さない。
		 */
		void FormatCallstack(void* const* frames, const uint32_t count, char* const buffer, const size_t capacity)
		{
			buffer[0] = '\0';
			if (count == 0)
			{
				return;
			}
			StackFrameSymbol symbols[MaxCallstackFrames]{};
			PlatformStackWalk::Symbolize(frames, count, symbols);

			size_t used{ 0 };
			for (uint32_t index{ 0 }; index < count && used + 1 < capacity; ++index)
			{
				const StackFrameSymbol& symbol{ symbols[index] };
				const char* const module{ symbol.moduleName[0] != '\0' ? symbol.moduleName : "?" };
				int32_t written{ 0 };
				if (symbol.function[0] != '\0' && symbol.line != 0)
				{
					written = std::snprintf(buffer + used, capacity - used, "  #%02u %s!%s  %s(%u)\n",
						index, module, symbol.function, symbol.file, symbol.line);
				}
				else if (symbol.function[0] != '\0')
				{
					written = std::snprintf(buffer + used, capacity - used, "  #%02u %s!%s\n", index, module, symbol.function);
				}
				else
				{
					written = std::snprintf(buffer + used, capacity - used, "  #%02u %s+0x%llx\n", index, module,
						static_cast<unsigned long long>(symbol.address - symbol.moduleBase));
				}
				if (written <= 0)
				{
					break;
				}
				used = (std::min)(capacity - 1, used + static_cast<size_t>(written));

				if (std::strcmp(symbol.function, "main") == 0 || std::strcmp(symbol.function, "wWinMain") == 0)
				{
					break; // これより外は CRT の起動コードだけ
				}
			}
		}

		[[nodiscard]] bool ShouldReportEnsure(const std::source_location location)
		{
			const unsigned long long site = HashEnsureSite(location);
			std::size_t slot = static_cast<std::size_t>(site % EnsureSiteCapacity);
			for (std::size_t probe = 0; probe < EnsureSiteCapacity; ++probe)
			{
				unsigned long long expected = 0;
				if (GReportedEnsureSites[slot].compare_exchange_strong(
					expected, site, std::memory_order_relaxed))
				{
					return true;
				}
				if (expected == site)
				{
					return false;
				}
				slot = (slot + 1) % EnsureSiteCapacity;
			}

			return true;
		}

		[[nodiscard]] const char* ToString(const AssertionKind kind)
		{
			switch (kind)
			{
			case AssertionKind::Assert: return "Assert";
			case AssertionKind::Expects: return "Expects";
			case AssertionKind::Verify: return "Verify";
			case AssertionKind::Ensure: return "Ensure";
			case AssertionKind::Check: return "Check";
			default: return "Unknown";
			}
		}

		[[nodiscard]] AssertionAction DefaultAction(const AssertionKind kind)
		{
			if (kind == AssertionKind::Ensure)
			{
				return AssertionAction::Continue;
			}

			if (PlatformMisc::IsDebuggerPresent())
			{
				return AssertionAction::Break;
			}
			return AssertionAction::Abort;
		}

		[[noreturn]] void AbortProcess()
		{
			std::abort();
		}
	}

	AssertionHandler SetAssertionHandler(const AssertionHandler handler) noexcept
	{
		return GAssertionHandler.exchange(handler, std::memory_order_acq_rel);
	}

	void ReportAssertionFailure(
		const AssertionKind kind,
		const char* expression,
		const std::source_location location,
		const char8_t* format,
		...) noexcept
	{
		if (kind == AssertionKind::Ensure && !ShouldReportEnsure(location))
		{
			return;
		}

		char message[1024]{};
		if (format)
		{
			va_list args;
			va_start(args, format);
			std::vsnprintf(
				message,
				sizeof(message),
				reinterpret_cast<const char*>(format),
				args);
			va_end(args);
		}

		const auto threadId = static_cast<unsigned long long>(
			std::hash<std::thread::id>{}(std::this_thread::get_id()));
		const AssertionFailure failure{
			.kind = kind,
			.expression = expression ? expression : "",
			.message = reinterpret_cast<const char8_t*>(message),
			.location = location,
			.threadId = threadId,
		};

		AssertionAction action = DefaultAction(kind);
		if (const AssertionHandler handler = GAssertionHandler.load(std::memory_order::acquire))
		{
			action = handler(failure);
		}

		// 止まる(Abort/Break)ときだけスタックを出す。Continue(Ensure・テストの捕捉ハンドラ)は従来どおり軽いまま。
		// skip=1 で ReportAssertionFailure 自身を落とし、#00 を assert を書いた関数にする。
		// 取得(安価)はここで、解決(PDB 読み込みで遅い)はヘッダを出した後。解決で詰まっても要点は残る。
		void* frames[MaxCallstackFrames]{};
		const uint32_t frameCount{
			action != AssertionAction::Continue ? PlatformStackWalk::Capture(frames, MaxCallstackFrames, 1) : 0u };

		// stderr へは PlatformMisc::WriteToStdErr(コンソールなら UTF-16 で書くので日本語のメッセージが化けない)。
		char header[4096]{};
		const int32_t headerLength{ std::snprintf(
			header,
			sizeof(header),
			"[%s] Expression: %s\nMessage: %s\nLocation: %s(%u) in %s\nThread: %llu\n",
			ToString(kind),
			failure.expression,
			message[0] ? message : "<none>",
			location.file_name(),
			location.line(),
			location.function_name(),
			threadId) };
		if (headerLength > 0)
		{
			PlatformMisc::WriteToStdErr(std::u8string_view{ reinterpret_cast<const char8_t*>(header),
				(std::min)(static_cast<size_t>(headerLength), sizeof(header) - 1) });
		}

		char callstack[8192]{};
		if (frameCount != 0)
		{
			FormatCallstack(frames, frameCount, callstack, sizeof(callstack));
			PlatformMisc::WriteToStdErr(u8"Callstack:\n");
			PlatformMisc::WriteToStdErr(std::u8string_view{ reinterpret_cast<const char8_t*>(callstack) });
		}

		if (!GIsReportingAssertion)
		{
			GIsReportingAssertion = true;
			ZEN_LOG(
				LogAssertion,
				Error,
				u8"[{Kind}] {Expression} | {Message} | {File}({Line}) in {Function} | thread={ThreadId}",
				ToString(kind),
				failure.expression,
				message[0] ? message : "<none>",
				location.file_name(),
				location.line(),
				location.function_name(),
				threadId);
			if (callstack[0] != '\0')
			{
				ZEN_LOG(LogAssertion, Error, u8"Callstack:\n{Callstack}", static_cast<const char*>(callstack));
			}
			Logger::Flush();
			GIsReportingAssertion = false;
		}

		if (action == AssertionAction::Continue)
		{
			return;
		}
		if (action == AssertionAction::Break)
		{
			PlatformMisc::DebugBreak();
		}
		AbortProcess();
	}
}
