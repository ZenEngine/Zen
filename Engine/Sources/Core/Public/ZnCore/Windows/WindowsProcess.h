#pragma once
#include <ZnCore/PlatformBase/PlatformBaseProcess.h>
#include <ZnCore/Misc/Path.h>

namespace zen
{
	class WindowsProcess : public detail::PlatformBaseProcess
	{
	public:
		static void Sleep(Duration duration);
		[[nodiscard]] static Path ExecutablePath();
		[[nodiscard]] static Path ExecutableDirectory();
	};

	using PlatformProcess = WindowsProcess;
}
