#pragma once
#include <ZnMinimalCore/PlatformBase/PlatformBaseProcess.h>

namespace zen
{
	class WindowsProcess : public detail::PlatformBaseProcess
	{
	public:
		static void Sleep(Duration duration);
	};

	using PlatformProcess = WindowsProcess;
}