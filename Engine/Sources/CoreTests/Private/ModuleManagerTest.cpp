#include <ZnCore/Modules/IModule.h>
#include <gtest/gtest.h>

#include <ZnCore/Modules/ModuleManager.h>

namespace modtest
{
	struct UnitTestModule final : zen::IModule
	{
		inline static int s_startups{ 0 };
		inline static int s_shutdowns{ 0 };
		void StartupModule() override { ++s_startups; }
		void ShutdownModule() override { ++s_shutdowns; }
	};

	struct FirstDuplicateModule final : zen::IModule {};
	struct SecondDuplicateModule final : zen::IModule {};
	inline int firstDuplicateFactoryCalls{ 0 };
	inline int secondDuplicateFactoryCalls{ 0 };

	zen::IModule* CreateFirstDuplicateModule()
	{
		++firstDuplicateFactoryCalls;
		return new FirstDuplicateModule{};
	}

	zen::IModule* CreateSecondDuplicateModule()
	{
		++secondDuplicateFactoryCalls;
		return new SecondDuplicateModule{};
	}
}

// 静的モジュールとして登録(起動時にregistrarが ModuleManager へ名前→ファクトリを登録)。
ZEN_IMPLEMENT_MODULE(modtest::UnitTestModule, ZenUnitTestModule)

namespace
{
	TEST(ModuleManagerTest, LoadStartsGetAndUnload)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		modtest::UnitTestModule::s_startups = 0;
		modtest::UnitTestModule::s_shutdowns = 0;

		EXPECT_FALSE(manager.IsModuleLoaded(u8"ZenUnitTestModule"));

		zen::IModule* loaded{ manager.LoadModule(u8"ZenUnitTestModule") };
		ASSERT_NE(loaded, nullptr);
		EXPECT_EQ(modtest::UnitTestModule::s_startups, 1);
		EXPECT_TRUE(manager.IsModuleLoaded(u8"ZenUnitTestModule"));
		EXPECT_EQ(manager.GetModule(u8"ZenUnitTestModule"), loaded);

		// 二重ロードは冪等(再Startupしない)。
		EXPECT_EQ(manager.LoadModule(u8"ZenUnitTestModule"), loaded);
		EXPECT_EQ(modtest::UnitTestModule::s_startups, 1);

		manager.UnloadModule(u8"ZenUnitTestModule");
		EXPECT_EQ(modtest::UnitTestModule::s_shutdowns, 1);
		EXPECT_FALSE(manager.IsModuleLoaded(u8"ZenUnitTestModule"));

		// アンロード後は再ロードできる(再登録は不要、ファクトリは残っている)。
		EXPECT_NE(manager.LoadModule(u8"ZenUnitTestModule"), nullptr);
		EXPECT_EQ(modtest::UnitTestModule::s_startups, 2);
		manager.UnloadModule(u8"ZenUnitTestModule");
	}

	TEST(ModuleManagerTest, UnknownModule)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		EXPECT_EQ(manager.GetModule(u8"NoSuchModule"), nullptr);
		EXPECT_FALSE(manager.IsModuleLoaded(u8"NoSuchModule"));
		// 未登録 → (Windowsでは Zen-*.dll ロードを試み失敗) → nullptr。
		EXPECT_EQ(manager.LoadModule(u8"DefinitelyMissingModule"), nullptr);
	}

	TEST(ModuleManagerTest, DuplicateRegistrationKeepsOriginalFactory)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		modtest::firstDuplicateFactoryCalls = 0;
		modtest::secondDuplicateFactoryCalls = 0;
		manager.RegisterStaticModule(u8"ZenDuplicateFactoryTest", &modtest::CreateFirstDuplicateModule);
		manager.RegisterStaticModule(u8"ZenDuplicateFactoryTest", &modtest::CreateSecondDuplicateModule);

		zen::IModule* const loaded{ manager.LoadModule(u8"ZenDuplicateFactoryTest") };
		ASSERT_NE(loaded, nullptr);
		EXPECT_EQ(modtest::firstDuplicateFactoryCalls, 1);
		EXPECT_EQ(modtest::secondDuplicateFactoryCalls, 0);

		manager.UnloadModule(u8"ZenDuplicateFactoryTest");
		manager.UnloadModule(u8"ZenDuplicateFactoryTest");
	}

	TEST(ModuleManagerTest, DefaultModuleHooksAndUnloadAllAreSafe)
	{
		zen::IModule defaultModule{};
		defaultModule.StartupModule();
		defaultModule.ShutdownModule();

		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		manager.RegisterStaticModule(
			u8"ZenDuplicateFactoryTest",
			&modtest::CreateFirstDuplicateModule);
		ASSERT_NE(manager.LoadModule(u8"ZenUnitTestModule"), nullptr);
		ASSERT_NE(manager.LoadModule(u8"ZenDuplicateFactoryTest"), nullptr);
		manager.UnloadAll();

		EXPECT_FALSE(manager.IsModuleLoaded(u8"ZenUnitTestModule"));
		EXPECT_FALSE(manager.IsModuleLoaded(u8"ZenDuplicateFactoryTest"));
		manager.UnloadAll();
	}
}
