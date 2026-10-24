#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Windows/WindowsWrapper.h>

#include <filesystem>
#include <memory>

// self-contained 配布形(<binaries>/managed-selfcontained = publish-selfcontained.ps1 の出力)からの
// ブートを検証する: 同梱 hostfxr の検出 → initialize_for_dotnet_command_line → ZenManaged ロード →
// スクリプト実行まで。publish 未実行の環境では SKIP。
//
// 注: 同一プロセスで既に共有ランタイムが初期化済みの場合(全スイート実行時)、CoreCLR は
// Success_HostAlreadyInitialized で同居動作になる。**真の self-contained 起動**の検証は単独プロセス実行
// (--gtest_filter=ScriptSelfContainedTest.*)で行う(CI/手元確認の手順)。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] std::filesystem::path SelfContainedDirectory()
		{
			wchar_t exePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, exePath, MAX_PATH);
			// <binaries>/win64/<config>/Zen-ScriptingTests.exe → <binaries>/managed-selfcontained
			return std::filesystem::path{ exePath }.parent_path().parent_path().parent_path()
				/ L"managed-selfcontained";
		}
	}

	TEST(ScriptSelfContainedTest, BootsFromBundledRuntime)
	{
		const std::filesystem::path directory{ SelfContainedDirectory() };
		if (!std::filesystem::exists(directory / L"hostfxr.dll")
			|| !std::filesystem::exists(directory / L"ZenManagedBundle.dll"))
		{
			GTEST_SKIP() << "self-contained publish がありません(Sources/Managed/publish-selfcontained.ps1)。";
		}

		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		ScriptHostDesc desc{};
		desc.managedDirectory = directory.u8string();
		ASSERT_TRUE(host.Initialize(desc)) << "self-contained ブートに失敗";

		// 組み込みスクリプトが動く(SelfTestScript が +X へ移動)ところまで=ランタイム実行の実証。
		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			EXPECT_TRUE(sink->IsScriptType(StringView{ u8"ZenManaged.SelfTest.SelfTestScript" }));

			const EntityHandle id{ world.CreateEntity("self-contained") };
			world.GetEntity(id)->AddComponent(new TransformComponent());
			sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.SelfTestScript" }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f, .frameNumber = 1 });
			EXPECT_FLOAT_EQ(
				world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 1.0f);
			sink->OnScriptDetached(id, StringView{ u8"ZenManaged.SelfTest.SelfTestScript" });
		}
		host.Shutdown();
	}
}
