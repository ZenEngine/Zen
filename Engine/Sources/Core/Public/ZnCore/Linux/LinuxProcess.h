#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/PlatformBase/PlatformBaseProcess.h>
#include <ZnCore/Misc/Path.h>

namespace zen
{
	class ZNCORE_API LinuxProcess : public detail::PlatformBaseProcess
	{
	public:
		static void Sleep(Duration duration);
		[[nodiscard]] static Path ExecutablePath();
		[[nodiscard]] static Path ExecutableDirectory();
	};

	using PlatformProcess = LinuxProcess;
}
