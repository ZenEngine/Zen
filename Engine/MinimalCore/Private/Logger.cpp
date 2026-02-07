#include <ZnMinimalCore/Logging/Logger.h>

#include <ctime>
#include <iomanip>
#include <iostream>
#include <sstream>

namespace zen
{
	LogCategory::LogCategory(std::string name)
		: _name{ std::move(name) }
	{
	}

	const std::string& LogCategory::GetName() const noexcept
	{
		return _name;
	}

	Logger::Logger()
		: _minimumLevel{ ToUnderlying(LogLevel::Trace) }
	{
	}

	Logger& Logger::Get()
	{
		static Logger instance{};
		return instance;
	}

	void Logger::AddSink(std::shared_ptr<ILogSink> sink)
	{
		if (!sink)
		{
			return;
		}

		std::lock_guard<std::mutex> lock(_sinksMutex);
		_sinks.push_back(std::move(sink));
	}

	void Logger::ClearSinks()
	{
		std::lock_guard<std::mutex> lock(_sinksMutex);
		_sinks.clear();
	}

	void Logger::SetMinimumLevel(LogLevel level)
	{
		_minimumLevel.store(ToUnderlying(level), std::memory_order_relaxed);
	}

	LogLevel Logger::GetMinimumLevel() const
	{
		return static_cast<LogLevel>(_minimumLevel.load(std::memory_order_relaxed));
	}

	void Logger::Write(const LogEntry& entry)
	{
		std::vector<std::shared_ptr<ILogSink>> sinks;
		{
			std::lock_guard<std::mutex> lock(_sinksMutex);
			sinks = _sinks;
		}

		if (sinks.empty())
		{
			return;
		}

		std::lock_guard<std::mutex> writeLock(_writeMutex);
		for (const auto& sink : sinks)
		{
			sink->Write(entry);
		}
	}

	namespace
	{
		std::tm GetLocalTime(std::time_t timeValue)
		{
			std::tm localTime{};
		#if defined(ZEN_PLATFORM_WINDOWS)
			localtime_s(&localTime, &timeValue);
		#else
			localtime_r(&timeValue, &localTime);
		#endif
			return localTime;
		}

		std::string_view ToLogLevelString(LogLevel level)
		{
			switch (level)
			{
			case LogLevel::Trace:
				return "Trace";
			case LogLevel::Debug:
				return "Debug";
			case LogLevel::Information:
				return "Information";
			case LogLevel::Warning:
				return "Warning";
			case LogLevel::Error:
				return "Error";
			case LogLevel::Critical:
				return "Critical";
			case LogLevel::None:
				return "None";
			default:
				return "Unknown";
			}
		}
	}

	void ConsoleLogSink::Write(const LogEntry& entry)
	{
		const auto timeValue = std::chrono::system_clock::to_time_t(entry.timestamp);
		const auto localTime = GetLocalTime(timeValue);

		std::ostringstream stream;
		stream << std::put_time(&localTime, "%Y-%m-%d %H:%M:%S");
		stream << " [" << ToLogLevelString(entry.level) << "]";
		stream << " [" << entry.category << "]";
		stream << " [T:" << entry.threadId << "] ";
		stream << entry.message;
		stream << '\n';
		std::clog << stream.str();
	}
}
