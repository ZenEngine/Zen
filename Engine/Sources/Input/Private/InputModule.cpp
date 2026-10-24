#include <ZnCore/Memory/Memory.h>
#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleManager.h>

namespace zen::input
{
	class InputModule final : public IModule
	{
	};
}

ZEN_IMPLEMENT_MODULE(zen::input::InputModule, Input)
