#include "../Launcher.h"
#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Misc/CommandLine.h>

#if ZEN_PLATFORM_LINUX
ZEN_IMPLEMENT_MODULE_MEMORY_OVERRIDES()

int main(int argc, char* argv[])
{
	if (!zen::CommandLine::Get().Parse(argc, argv))
	{
		return 1;
	}
	return zen::MainRun();
}
#endif
