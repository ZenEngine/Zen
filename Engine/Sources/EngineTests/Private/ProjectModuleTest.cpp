#include <ZnCore/Modules/IModule.h>
#include <gtest/gtest.h>

#include <ZnCore/Modules/ModuleManager.h>

#if ZEN_PLATFORM_WINDOWS
#include <ZnCore/Windows/WindowsWrapper.h>
#endif

namespace
{
	// プロセスに Zen-Project.dll が載っているか。
	// Debug(モジュラー)= LoadModule の間だけ載る(ロード時依存にしない・FreeLibrary で外れる)。
	// それ以外 = EXE に静的リンクされ、一度も載らない(載ればエンジン一式の 2 組目 = 確保器・ログ・Tracy ができている)。
	[[nodiscard]] bool IsProjectDllMapped()
	{
#if ZEN_PLATFORM_WINDOWS
		return ::GetModuleHandleW(L"Zen-Project.dll") != nullptr;
#else
		return false;
#endif
	}

	[[nodiscard]] bool ExpectDllWhileLoaded()
	{
#if ZEN_PLATFORM_WINDOWS && ZEN_BUILD_DEBUG
		return true;
#else
		return false;
#endif
	}

	TEST(ProjectModuleTest, LoadsStartsAndUnloadsProjectModule)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		EXPECT_FALSE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_FALSE(IsProjectDllMapped()) << "読み込む前から DLL が載っている(ロード時依存になっている)";

		zen::IModule* const project{ manager.LoadModule(u8"Project") };
		ASSERT_NE(project, nullptr);
		EXPECT_TRUE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_EQ(manager.LoadModule(u8"Project"), project);
		EXPECT_EQ(IsProjectDllMapped(), ExpectDllWhileLoaded());

		manager.UnloadModule(u8"Project");
		EXPECT_FALSE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_FALSE(IsProjectDllMapped()) << "外したあとも DLL が残っている(FreeLibrary されていない)";
		manager.UnloadModule(u8"Project");
	}

	// 外したあと同じ名前で読み直せ、名前での取得・状態・再アンロードが新しい方に効く
	// (Debug = DLL の経路、それ以外 = 静的登録の経路)。
	TEST(ProjectModuleTest, ReloadsAfterUnload)
	{
		zen::ModuleManager& manager{ zen::ModuleManager::Get() };
		ASSERT_NE(manager.LoadModule(u8"Project"), nullptr);
		manager.UnloadModule(u8"Project");
		ASSERT_FALSE(manager.IsModuleLoaded(u8"Project"));

		zen::IModule* const reloaded{ manager.LoadModule(u8"Project") };
		ASSERT_NE(reloaded, nullptr);
		EXPECT_TRUE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_EQ(manager.GetModule(u8"Project"), reloaded);
		EXPECT_EQ(manager.LoadModule(u8"Project"), reloaded);
		EXPECT_EQ(IsProjectDllMapped(), ExpectDllWhileLoaded());

		manager.UnloadModule(u8"Project");
		EXPECT_FALSE(manager.IsModuleLoaded(u8"Project"));
		EXPECT_EQ(manager.GetModule(u8"Project"), nullptr);
		EXPECT_FALSE(IsProjectDllMapped());
	}
}
