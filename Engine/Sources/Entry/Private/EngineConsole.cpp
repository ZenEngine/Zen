#include "EngineConsole.h"

namespace zen
{
	EngineConsoleTargets& ConsoleTargets()
	{
		static EngineConsoleTargets targets{};
		return targets;
	}
}
