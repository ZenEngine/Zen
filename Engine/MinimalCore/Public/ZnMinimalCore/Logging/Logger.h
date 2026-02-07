#pragma once
#include <ZnMinimalCore/CoreTypes.h>
#include <atomic>
#include <chrono>
#include <memory>
#include <mutex>
#include <sstream>
#include <string>
#include <string_view>
#include <thread>
#include <utility>
#include <vector>

namespace zen
{
	enum class LogLevel : uint8_t
	{
		Trace = 0,
		Debug = 1,
		Information = 2,
		Warning = 3,
		Error = 4,
		Critical = 5,
		None = 6
	};

	class LogCategory final
	{
	public:
		explicit LogCategory(std::string name);

		[[nodiscard]] const std::string& GetName() const noexcept;

	private:
		std::string _name;
	};

	struct LogEntry final
	{
		std::chrono::system_clock::time_point timestamp;
		LogLevel level;
		std::string category;
		std::string message;
		std::thread::id threadId;
	};

	class ILogSink
	{
	public:
		virtual ~ILogSink() = default;
		virtual void Write(const LogEntry& entry) = 0;
	};

	class ConsoleLogSink final : public ILogSink
	{
	public:
		void Write(const LogEntry& entry) override;
	};

	namespace detail
	{
		template<typename... Args>
		std::string BuildMessage(std::string_view message, Args&&... args)
		{
			if constexpr (sizeof...(Args) == 0)
			{
				return std::string(message);
			}

			std::ostringstream stream;
			stream << message;
			((stream << ' ' << std::forward<Args>(args)), ...);
			return stream.str();
		}
	}

	class Logger final
	{
	public:
		static Logger& Get();

		void AddSink(std::shared_ptr<ILogSink> sink);
		void ClearSinks();
		void SetMinimumLevel(LogLevel level);
		[[nodiscard]] LogLevel GetMinimumLevel() const;

		template<typename... Args>
		void Log(const LogCategory& category, LogLevel level, std::string_view message, Args&&... args)
		{
			if (level == LogLevel::None)
			{
				return;
			}

			const auto minimumLevel = _minimumLevel.load(std::memory_order_relaxed);
			if (ToUnderlying(level) < minimumLevel)
			{
				return;
			}

			LogEntry entry{};
			entry.timestamp = std::chrono::system_clock::now();
			entry.level = level;
			entry.category = category.GetName();
			entry.message = detail::BuildMessage(message, std::forward<Args>(args)...);
			entry.threadId = std::this_thread::get_id();
			Write(entry);
		}

	private:
		Logger();
		void Write(const LogEntry& entry);

		static constexpr uint8_t ToUnderlying(LogLevel level) noexcept
		{
			return static_cast<uint8_t>(level);
		}

		std::vector<std::shared_ptr<ILogSink>> _sinks;
		std::mutex _sinksMutex;
		std::mutex _writeMutex;
		std::atomic<uint8_t> _minimumLevel;
	};
}

#define ZLOG(category, level, message, ...) ::zen::Logger::Get().Log(category, level, message __VA_OPT__(,) __VA_ARGS__)
