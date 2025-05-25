#pragma once
#include <cstdint>


#define ZEN_LOG(CategoryName, LogLevel, Format, ...)

#define ZEN_DEFINE_LOG_CATEGORY(CategoryName) 

namespace zen
{



	class LogSink
	{
	public:
        virtual ~LogSink() = default;

        virtual void SinkIt() = 0;
        virtual void Flush() = 0;
	};
}