#include <ZnCore/Linux/LinuxProcess.h>
#include <ZnCore/Strings/String.h>

#include <cerrno>
#include <ctime>
#include <unistd.h>
#include <vector>

namespace zen
{
	void LinuxProcess::Sleep(Duration duration)
	{
		timespec request{};
		request.tv_sec = static_cast<time_t>(duration.AsSecs());
		request.tv_nsec = static_cast<long>(duration.AsSubsecsNanos());
		timespec remaining{};
		// シグナル割り込み(EINTR)時は残り時間で再開する。
		while (::nanosleep(&request, &remaining) != 0 && errno == EINTR)
		{
			request = remaining;
		}
	}

	Path LinuxProcess::ExecutablePath()
	{
		std::vector<char> buffer(512);
		for (;;)
		{
			const ssize_t length{ ::readlink("/proc/self/exe", buffer.data(), buffer.size()) };
			if (length < 0)
			{
				return {};
			}
			if (static_cast<size_t>(length) < buffer.size())
			{
				const StringView view{ AsUtf8(buffer.data(), static_cast<size_t>(length)) };
				return PathOps::Normalize(view);
			}
			buffer.resize(buffer.size() * 2);
		}
	}

	Path LinuxProcess::ExecutableDirectory()
	{
		return PathOps::Parent(ExecutablePath());
	}
}
