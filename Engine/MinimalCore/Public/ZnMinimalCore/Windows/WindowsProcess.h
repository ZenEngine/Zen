#pragma once

namespace zen
{
	class WindowsProcess
	{
	public:
		static void Sleep(float seconds);
	};

	using PlatformProcess = WindowsProcess;
}