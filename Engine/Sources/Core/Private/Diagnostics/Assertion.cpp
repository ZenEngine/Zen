#include <ZnCore/Windows/WindowsMisc.h>
#include <ZnCore/AssertionMacros.h>

#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/Logging/Log.h>

#include <atomic>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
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

		std::fprintf(
			stderr,
			"[%s] Expression: %s\nMessage: %s\nLocation: %s(%u) in %s\nThread: %llu\n",
			ToString(kind),
			failure.expression,
			message[0] ? message : "<none>",
			location.file_name(),
			location.line(),
			location.function_name(),
			threadId);
		std::fflush(stderr);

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
