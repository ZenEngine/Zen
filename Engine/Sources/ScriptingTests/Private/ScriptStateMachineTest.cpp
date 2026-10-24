#include <ZnCore/Math/Vector3.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Windows/WindowsWrapper.h> // GetModuleFileNameW(テスト exe の場所からリポジトリルートを導出)

#include <chrono>
#include <filesystem>
#include <memory>
#include <thread>
#include <ZenTesting/TempDirectory.h>
#include "ScriptTestManagedDirectory.h"

// エンジンの管理モジュール(Zen.StateMachine)を参照するゲームのスクリプトの実地検証(Docs/Design/StateMachine.md §1.3)。
// Sandbox の Game.dll の StateMachineSample(待機 Y=0.5 → 0.2 秒後に上昇 Y=1 → タスクで 3 フレーム → 着地 Y=2)を動かし、
// (1) ゲームの ALC から Zen.StateMachine がエンジン常駐として解決される、(2) After・タスクの完了・遷移が実ホストの
// 時計とポンプで進む、(3) ホットリロードの後も動く、を C++ 側から高さで観測する。Game.dll 未ビルド環境では SKIP。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] std::filesystem::path RepositoryRoot()
		{
			// テスト exe = <Engine>/binaries/win64/<config>/ → リポジトリルートへ 4 つ上がる。
			wchar_t exePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, exePath, MAX_PATH);
			return std::filesystem::path{ exePath }.parent_path().parent_path().parent_path().parent_path().parent_path();
		}

		[[nodiscard]] float HeightOf(World& world, EntityHandle id)
		{
			return world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY();
		}
	}

	TEST(ScriptStateMachineTest, GameScriptRunsStateMachineAndSurvivesHotReload)
	{
		const std::filesystem::path root{ RepositoryRoot() };
		const std::filesystem::path sourceDll{ root / L"Samples" / L"Sandbox" / L"Binaries" / L"Managed" / L"Game.dll" };
		if (!std::filesystem::exists(sourceDll))
		{
			// サンプル(Samples/Sandbox)はリポジトリに含まれない(.gitignore)= 環境の事実なので SKIP。
			GTEST_SKIP() << "Game.dll がありません(dotnet build Samples/Sandbox/Scripts/Sandbox.Game.csproj)。";
		}
		if (!std::filesystem::exists(zen::test::ScriptTestManagedDirectory() / L"Zen.StateMachine.dll"))
		{
			FAIL() << "Zen.StateMachine.dll がありません(dotnet build Engine/Sources/Managed/Zen.StateMachine)。";
		}

		// temp へコピー(上書きでホットリロードを起こせるように)。
		const zen::test::TempDirectory scratch{ "ZenScriptStateMachineTest" };
		const std::filesystem::path tempDir{ scratch.Path() };
		const std::filesystem::path tempDll{ tempDir / L"Game.dll" };
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);

		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		ScriptHostDesc desc{ zen::test::ScriptTestHostDesc() };
		desc.gameAssemblyPath = tempDll.u8string();
		if (!host.Initialize(desc))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		ASSERT_TRUE(sink->IsScriptType(StringView{ u8"Game.StateMachineSample" }));

		const EntityHandle id{ world.CreateEntity("machine") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		sink->OnScriptAttached(id, StringView{ u8"Game.StateMachineSample" }, {});

		uint64_t frame{ 0 };
		const auto tick{ [&](float dt) { scheduler.Tick(TickGroup::Update, TickInfo{ dt, ++frame }); } };

		// 最初の処理点で待機(Y=0.5)に入る(初期値 0 と区別できる高さ)。
		tick(0.05f);
		EXPECT_FLOAT_EQ(HeightOf(world, id), 0.5f) << "状態機械が動いていない(Zen.StateMachine が解決できていない可能性)";

		// 0.2 秒(0.05 × 4)で上昇、そこからタスクの 3 フレームで着地。
		for (int i{ 0 }; i < 4; ++i)
		{
			tick(0.05f);
		}
		EXPECT_FLOAT_EQ(HeightOf(world, id), 1.0f) << "After(0.2) で上昇していない";
		for (int i{ 0 }; i < 3; ++i)
		{
			tick(0.05f);
		}
		EXPECT_FLOAT_EQ(HeightOf(world, id), 2.0f) << "タスクの完了で着地していない";

		// --- ホットリロード: 上書き → 世代が上がる → 記録から作り直された個体で、状態機械が初めから動く。
		const int32_t generation{ host.GetAssemblyGeneration() };
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);
		for (int i{ 0 }; i < 100 && host.GetAssemblyGeneration() <= generation; ++i)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			tick(0.0f); // 時計を進めずにリロードだけ待つ
		}
		ASSERT_GT(host.GetAssemblyGeneration(), generation) << "ホットリロードが起きていない";
		tick(0.05f);
		EXPECT_FLOAT_EQ(HeightOf(world, id), 0.5f) << "リロード後の個体が初期状態から始まっていない";
		for (int i{ 0 }; i < 7; ++i)
		{
			tick(0.05f);
		}
		EXPECT_FLOAT_EQ(HeightOf(world, id), 2.0f) << "リロード後に状態機械が進んでいない";

		sink->OnScriptDetached(id, StringView{ u8"Game.StateMachineSample" });
		host.Shutdown();
	}
}
