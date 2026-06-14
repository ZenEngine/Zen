#include <ZnCore/Logging/Log.h>
#include <ZnCore/Hal/PlatformMisc.h>
#include <ZnCore/DateTime.h>

#include <algorithm>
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
		[[nodiscard]] const char* ToString(LogVerbosity verbosity)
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

		/**
		* ロガーの内部状態。関数ローカルstaticとして遅延構築され、プロセス終了時に
		* ライタースレッドをジョインして残りを書き切る。
		*/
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

			void Enqueue(const char* line, size_t length)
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

			/** 静的破棄後にログが来た場合のフォールバック判定用。atomic<bool>は自明破棄なので破棄後も読める。 */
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
				// デバッガ出力(Windowsでは内部でOutputDebugStringWへUTF-16変換して渡す)。
				// ログ本文はUTF-8なのでchar8_tビューとして渡す。
				PlatformMisc::LogToDebugger(
					std::u8string_view{ reinterpret_cast<const char8_t*>(block.data()), block.size() });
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
			std::thread _worker{};
		};

		std::atomic<bool> LoggerState::s_alive{ false };

		LoggerState& GetLoggerState()
		{
			static LoggerState state{};
			return state;
		}
	}

	void Logger::LogMessage(const LogCategoryBase& category, LogVerbosity verbosity, const char* format, ...)
	{
		// 呼び出しスレッドで行を完成させる(可変長引数の寿命と順序保証のため)。
		char message[2048];
		{
			va_list args;
			va_start(args, format);
			std::vsnprintf(message, sizeof(message), format, args);
			va_end(args);
		}

		char line[2304];
		int lineLength{ 0 };
		{
			const DateTime now{ DateTime::Now() };
			const uint64_t threadId{ PlatformMisc::CurrentThreadId() };
			lineLength = std::snprintf(line, sizeof(line), "[%04d.%02u.%02u-%02u:%02u:%02u.%03u][%5llu][%s][%s] %s\n",
				now.year, now.month, now.day, now.hour, now.minute, now.second, now.millisecond,
				static_cast<unsigned long long>(threadId), category.GetName(), ToString(verbosity), message);
		}
		if (lineLength <= 0)
		{
			return;
		}
		const size_t length{ (std::min)(static_cast<size_t>(lineLength), sizeof(line) - 1) };

		if (!LoggerState::s_alive.load(std::memory_order::acquire))
		{
			// 初回ならここで構築される(構築済みで破棄された後は何もしない)。
			GetLoggerState();

			// 静的破棄後(他のグローバルのデストラクタ等)のログは同期フォールバック。
			if (!LoggerState::s_alive.load(std::memory_order::acquire))
			{
				std::fwrite(line, 1, length, stderr);
				return;
			}
		}

		GetLoggerState().Enqueue(line, length);

		if (verbosity == LogVerbosity::Fatal)
		{
			GetLoggerState().Flush();
			if (PlatformMisc::IsDebuggerPresent())
			{
				PlatformMisc::DebugBreak();
			}
			std::abort();
		}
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
}
