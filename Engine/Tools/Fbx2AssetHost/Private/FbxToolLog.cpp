#include "FbxToolLog.h"
#include <cstdarg>
#include <cstdio>
#include <cstring>
#include <string>

namespace zen
{
	namespace
	{
		thread_local ZenFbxLogFn t_logFn{ nullptr };
		thread_local void* t_logUser{ nullptr };
	}

	FbxLogScope::FbxLogScope(ZenFbxLogFn fn, void* user) noexcept
		: m_previousFn{ t_logFn }, m_previousUser{ t_logUser }
	{
		t_logFn = fn;
		t_logUser = user;
	}

	FbxLogScope::~FbxLogScope() noexcept
	{
		t_logFn = m_previousFn;
		t_logUser = m_previousUser;
	}

	void FbxLog(const int level, const char* format, ...)
	{
		char stackBuffer[1024];
		std::va_list args;
		va_start(args, format);
		std::va_list argsCopy;
		va_copy(argsCopy, args);
		const int needed{ std::vsnprintf(stackBuffer, sizeof(stackBuffer), format, args) };
		va_end(args);

		std::string heapBuffer{};
		const char* line{ stackBuffer };
		if (needed >= static_cast<int>(sizeof(stackBuffer)))
		{
			heapBuffer.resize(static_cast<size_t>(needed) + 1);
			std::vsnprintf(heapBuffer.data(), heapBuffer.size(), format, argsCopy);
			heapBuffer.resize(static_cast<size_t>(needed));
			line = heapBuffer.c_str();
		}
		va_end(argsCopy);
		if (needed < 0)
		{
			return;
		}

		// 末尾の改行は落とす(受け口は 1 行単位。stdout 出力時はこちらで付け直す)。
		size_t length{ std::strlen(line) };
		while (length > 0 && (line[length - 1] == '\n' || line[length - 1] == '\r'))
		{
			--length;
		}
		if (line == stackBuffer)
		{
			stackBuffer[length] = '\0';
		}
		else
		{
			heapBuffer.resize(length);
			line = heapBuffer.c_str();
		}

		if (t_logFn != nullptr)
		{
			t_logFn(t_logUser, level, line);
			return;
		}
		std::printf("%s\n", line);
		if (level >= 2)
		{
			std::fprintf(stderr, "%s\n", line);
		}
	}
}
