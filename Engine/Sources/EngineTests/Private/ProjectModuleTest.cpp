#include <ZnCore/Modules/IModule.h>
#include <gtest/gtest.h>

#include <ZnCore/Modules/ModuleManager.h>

namespace
{
	TEST(ProjectModuleTest, LoadsStartsAndUnloadsProjectDll)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		EXPECT_FALSE(manager.IsModuleLoaded(u8"Project"));

		zen::IModule* const project{ manager.LoadModule(u8"Project") };
		ASSERT_NE(project, nullptr);
		EXPECT_TRUE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_EQ(manager.LoadModule(u8"Project"), project);

		manager.UnloadModule(u8"Project");
		EXPECT_FALSE(manager.IsModuleLoaded(u8"Project"));
		manager.UnloadModule(u8"Project");
	}
}
