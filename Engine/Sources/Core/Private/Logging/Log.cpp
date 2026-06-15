#include <ZnCore/Logging/Log.h>

#include <ZnCore/DateTime.h>
#include <ZnCore/Hal/PlatformMisc.h>

#include <algorithm>
#include <array>
#include <atomic>
#include <condition_variable>
#include <cstdarg>
#include <cstdio>
#include <cstdlib>
#include <mutex>
#include <string_view>
#include <thread>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] const char* ToString(const LogVerbosity verbosity) noexcept
		{
			switch (verbosity)
			{
			case LogVerbosity::Fatal: return "Fatal";
			case LogVerbosity::Error: return "Error";
			case LogVerbosity::Warning: return "Warning";
			case LogVerbosity::Display: return "Display";
			case LogVerbosity::Log: return "Log";
			case LogVerbosity::Verbose: return "Verbose";
			case LogVerbosity::VeryVerbose: return "VeryVerbose";
			default: return "Unknown";
			}
		}

		class LoggerState final
		{
		public:
			LoggerState()
			{
				_worker = std::thread([this] { WorkerMain(); });
				s_alive.store(true, std::memory_order::release);
			}

			~LoggerState()
			{
				s_alive.store(false, std::memory_order::release);
				{
					std::lock_guard lock{ _mutex };
					_shutdownRequested = true;
				}
				_condition.notify_one();
				_worker.join();
			}

			void Enqueue(const char* line, const size_t length)
			{
				{
					std::lock_guard lock{ _mutex };
					_pending.insert(_pending.end(), line, line + length);
					_enqueuedBytes += length;
				}
				_condition.notify_one();
			}

			void Flush()
			{
				std::unique_lock lock{ _mutex };
				const uint64_t target{ _enqueuedBytes };
				_condition.notify_one();
				_flushedCondition.wait(lock, [this, target] { return _writtenBytes >= target; });
			}

			void SetExternalSink(Logger::ExternalSink sink, void* context)
			{
				Flush();
				std::lock_guard lock{ _mutex };
				_externalSink = sink;
				_externalSinkContext = context;
			}

			void SetStructuredSink(Logger::StructuredSink sink, void* context)
			{
				std::lock_guard lock{ _mutex };
				_structuredSink = sink;
				_structuredSinkContext = context;
			}

			void WriteStructured(
				const LogCategoryBase& category,
				const LogVerbosity verbosity,
				const FormattedUtf8<>& message)
			{
				Logger::StructuredSink sink{ nullptr };
				void* context{ nullptr };
				{
					std::lock_guard lock{ _mutex };
					sink = _structuredSink;
					context = _structuredSinkContext;
				}
				if (!sink)
				{
					return;
				}

				std::array<FormatFieldView, 16> fields{};
				for (size_t index{ 0 }; index < message.FieldCount(); ++index)
				{
					fields[index] = message.GetField(index);
				}
				sink(
					category,
					verbosity,
					message.ToView(),
					fields.data(),
					message.FieldCount(),
					context);
			}

			static std::atomic<bool> s_alive;

		private:
			void WorkerMain()
			{
				std::vector<char> local{};
				std::unique_lock lock{ _mutex };
				while (true)
				{
					_condition.wait(lock, [this] { return !_pending.empty() || _shutdownRequested; });
					if (_pending.empty() && _shutdownRequested)
					{
						break;
					}

					local.swap(_pending);
					const uint64_t bytes{ local.size() };
					lock.unlock();

					WriteToSinks(local);
					local.clear();

					lock.lock();
					_writtenBytes += bytes;
					_flushedCondition.notify_all();
				}
			}

			void WriteToSinks(std::vector<char>& block)
			{
				std::fwrite(block.data(), 1, block.size(), stderr);
				if (_externalSink)
				{
					_externalSink(block.data(), block.size(), _externalSinkContext);
				}
				PlatformMisc::LogToDebugger(
					std::u8string_view{
						reinterpret_cast<const char8_t*>(block.data()),
						block.size() });
			}

			std::mutex _mutex{};
			std::condition_variable _condition{};
			std::condition_variable _flushedCondition{};
			std::vector<char> _pending{};
			uint64_t _enqueuedBytes{ 0 };
			uint64_t _writtenBytes{ 0 };
			bool _shutdownRequested{ false };
			Logger::ExternalSink _externalSink{ nullptr };
			void* _externalSinkContext{ nullptr };
			Logger::StructuredSink _structuredSink{ nullptr };
			void* _structuredSinkContext{ nullptr };
			std::thread _worker{};
		};

		std::atomic<bool> LoggerState::s_alive{ false };

		LoggerState& GetLoggerState()
		{
			static LoggerState state{};
			return state;
		}
	}

	void Logger::LogFormatted(
		const LogCategoryBase& category,
		const LogVerbosity verbosity,
		const FormattedUtf8<>& message)
	{
		LoggerState& state{ GetLoggerState() };
		state.WriteStructured(category, verbosity, message);

		char line[2304]{};
		const DateTime now{ DateTime::Now() };
		const uint64_t threadId{ PlatformMisc::CurrentThreadId() };
		const int lineLength{ std::snprintf(
			line,
			sizeof(line),
			"[%04d.%02u.%02u-%02u:%02u:%02u.%03u][%5llu][%s][%s] %s\n",
			now.year,
			now.month,
			now.day,
			now.hour,
			now.minute,
			now.second,
			now.millisecond,
			static_cast<unsigned long long>(threadId),
			reinterpret_cast<const char*>(category.GetName()),
			ToString(verbosity),
			reinterpret_cast<const char*>(message.ToView().GetData())) };
		if (lineLength <= 0)
		{
			return;
		}

		const size_t length{
			(std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1) };
		if (!LoggerState::s_alive.load(std::memory_order::acquire))
		{
			if (!LoggerState::s_alive.load(std::memory_order::acquire))
			{
				std::fwrite(line, 1, length, stderr);
				return;
			}
		}

		state.Enqueue(line, length);
		if (verbosity == LogVerbosity::Fatal)
		{
			state.Flush();
			if (PlatformMisc::IsDebuggerPresent())
			{
				PlatformMisc::DebugBreak();
			}
			std::abort();
		}
	}

	void Logger::LogMessage(
		const LogCategoryBase& category,
		const LogVerbosity verbosity,
		const char* format,
		...)
	{
		char buffer[2049]{};
		va_list arguments;
		va_start(arguments, format);
		const int length{ std::vsnprintf(buffer, sizeof(buffer), format, arguments) };
		va_end(arguments);
		if (length <= 0)
		{
			return;
		}

		FormattedUtf8<> message{};
		message.Append(
			reinterpret_cast<const char8_t*>(buffer),
			(std::min)(static_cast<size_t>(length), sizeof(buffer) - 1));
		LogFormatted(category, verbosity, message);
	}

	void Logger::Flush()
	{
		if (LoggerState::s_alive.load(std::memory_order::acquire))
		{
			GetLoggerState().Flush();
		}
	}

	void Logger::SetExternalSink(const ExternalSink sink, void* context)
	{
		GetLoggerState().SetExternalSink(sink, context);
	}

	void Logger::SetStructuredSink(const StructuredSink sink, void* context)
	{
		GetLoggerState().SetStructuredSink(sink, context);
	}
}
