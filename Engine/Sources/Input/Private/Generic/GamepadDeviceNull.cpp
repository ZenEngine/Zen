#include <ZnInput/Gamepad.h>

#if !ZEN_PLATFORM_WINDOWS

namespace zen::input
{
	std::unique_ptr<IGamepadDevice> CreateDefaultGamepadDevice()
	{
		return nullptr;
	}
}

#endif
