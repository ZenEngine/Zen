#include <ZnCore/Math/Quaternion.h>
#include <ZnEngine/Entity/EntityId.h>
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

// Game アセンブリ(collectible ALC)のロードとホットリロードの実地検証。
// Sandbox の Game.dll(dotnet build Samples/Sandbox/Scripts)を temp へコピーして使い、
// 上書き→file watch→フレーム境界でのリロード→インスタンス再生成、を C++ 側から観測する。
// Game.dll 未ビルド環境では SKIP。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] std::filesystem::path SandboxGameDll()
		{
			// テスト exe = <Engine>/binaries/win64/<config>/ → リポジトリルートへ 4 つ上がる。
			wchar_t exePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, exePath, MAX_PATH);
			const std::filesystem::path root{
				std::filesystem::path{ exePath }.parent_path().parent_path().parent_path().parent_path().parent_path() };
			return root / L"Samples" / L"Sandbox" / L"Binaries" / L"Managed" / L"Game.dll";
		}

		[[nodiscard]] Quaternion RotationOf(World& world, EntityId id)
		{
			return world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalRotation();
		}

		[[nodiscard]] bool NearlyEqual(const Quaternion& a, const Quaternion& b)
		{
			const float dx{ a.GetX() - b.GetX() };
			const float dy{ a.GetY() - b.GetY() };
			const float dz{ a.GetZ() - b.GetZ() };
			const float dw{ a.GetW() - b.GetW() };
			return dx * dx + dy * dy + dz * dz + dw * dw < 1e-10f;
		}
	}

	TEST(ScriptHotReloadTest, GameAssemblyLoadsAndReloadsOnOverwrite)
	{
		const std::filesystem::path sourceDll{ SandboxGameDll() };
		if (!std::filesystem::exists(sourceDll))
		{
			GTEST_SKIP() << "Game.dll がありません(dotnet build Samples/Sandbox/Scripts/Sandbox.Game.csproj)。";
		}

		// temp へコピー(上書きイベントをテストが自由に起こせるように)。
		const std::filesystem::path tempDir{ std::filesystem::temp_directory_path() / L"ZenScriptHotReloadTest" };
		std::filesystem::create_directories(tempDir);
		const std::filesystem::path tempDll{ tempDir / L"Game.dll" };
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);

		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		ScriptHostDesc desc{};
		desc.gameAssemblyPath = tempDll.u8string();
		if (!host.Initialize(desc))
		{
			std::filesystem::remove_all(tempDir);
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		ASSERT_TRUE(sink->IsScriptType(StringView{ u8"Game.Rotator" }));

		const EntityId id{ world.CreateEntity("rotator") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		sink->OnScriptAttached(id, StringView{ u8"Game.Rotator" }, {});

		uint64_t frame{ 0 };
		const auto tick{ [&](float dt) { scheduler.Tick(TickGroup::Update, TickInfo{ dt, ++frame }); } };

		// Rotator が回している(=Game.dll のスクリプトが動いている)。
		const Quaternion before{ RotationOf(world, id) };
		tick(0.1f);
		ASSERT_FALSE(NearlyEqual(before, RotationOf(world, id)));

		// 上書き(内容は同じでよい=watch イベントが目的)→ デバウンス後の Update でリロードされる。
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);
		bool rotatedAfterReload{ false };
		for (int i{ 0 }; i < 100; ++i) // 最大 ~5 秒(デバウンス 300ms + ALC unload/load)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			const Quaternion beforeTick{ RotationOf(world, id) };
			tick(0.1f);
			// リロード完了フレームでも(再生成された新インスタンスが)回り続けていることを確認する。
			rotatedAfterReload = !NearlyEqual(beforeTick, RotationOf(world, id));
			if (i >= 12 && rotatedAfterReload) // デバウンス経過後に回っていれば成立
			{
				break;
			}
		}
		EXPECT_TRUE(rotatedAfterReload); // リロード後もスクリプトが動作している(記録から再生成された)

		host.Shutdown();
		std::filesystem::remove_all(tempDir);
	}
}
