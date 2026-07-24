#include <ZnCore/Modules/IModule.h>
#include <ZnCore/Modules/ModuleManager.h>

namespace zen
{
	class ProjectModule final : public IModule
	{
	public:
		void StartupModule() override
		{
		}

		void ShutdownModule() override
		{
		}
	};
}

ZEN_IMPLEMENT_MODULE(zen::ProjectModule, Project)
