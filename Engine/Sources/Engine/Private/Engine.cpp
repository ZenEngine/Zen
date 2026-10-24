#include <ZnEngine/Engine.h>

namespace zen
{
	Engine::Engine()
		: _subsystems{ *this, u8"engine subsystem" }
	{
	}

	Engine::~Engine() = default;
}
