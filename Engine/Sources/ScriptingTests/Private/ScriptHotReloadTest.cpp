#include <ZnCore/Math/Quaternion.h>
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
#include <fstream>
#include <memory>
#include <thread>
#include <ZenTesting/TempDirectory.h>
#include "ScriptTestManagedDirectory.h"

// Game アセンブリ(collectible ALC)のロードとホットリロードの実地検証。
// Sandbox の Game.dll(dotnet build Samples/Sandbox/Scripts)を temp へコピーして使い、
// 上書き→file watch→フレーム境界でのリロード→インスタンス再生成、を C++ 側から観測する。
//
// 検証の軸は **アセンブリ世代番号**(ScriptHost::GetAssemblyGeneration)であって「動き続けているか」
// ではない。後者だけだと watcher が一度も発火しなくてもテストが通ってしまう。壊れた DLL を書いても
// 世代が上がらず現用が動き続けること(トランザクショナルなリロード)まで見る。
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

		[[nodiscard]] Quaternion RotationOf(World& world, EntityHandle id)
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
			// サンプル(Samples/Sandbox)はリポジトリに含まれない(.gitignore)= 環境の事実なので SKIP。
			GTEST_SKIP() << "Game.dll がありません(dotnet build Samples/Sandbox/Scripts/Sandbox.Game.csproj)。";
		}

		// temp へコピー(上書きイベントをテストが自由に起こせるように)。
		const zen::test::TempDirectory scratch{ "ZenScriptHotReloadTest" };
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
		ASSERT_TRUE(sink->IsScriptType(StringView{ u8"Game.Rotator" }));

		const EntityHandle id{ world.CreateEntity("rotator") };
		world.GetEntity(id)->AddComponent(new TransformComponent());
		sink->OnScriptAttached(id, StringView{ u8"Game.Rotator" }, {});

		uint64_t frame{ 0 };
		const auto tick{ [&](float dt) { scheduler.Tick(TickGroup::Update, TickInfo{ dt, ++frame }); } };

		// 初回ロードで世代 >= 1。以後、世代が increments したことがリロード成立の証拠になる
		// (「回り続けている」だけでは watcher 不発と区別できない=検証にならない)。
		// 注: 世代はプロセス累積(CoreCLR は unload 不可=managed 側が生き続ける)なので、
		// 同一プロセスで先に別テストが Game.dll をロードしていると 1 より大きい(絶対値は見ない)。
		const int32_t initialGeneration{ host.GetAssemblyGeneration() };
		ASSERT_GE(initialGeneration, 1);

		// Rotator が回している(=Game.dll のスクリプトが動いている)。
		const Quaternion before{ RotationOf(world, id) };
		tick(0.1f);
		ASSERT_FALSE(NearlyEqual(before, RotationOf(world, id)));

		// 世代が変わるまで tick する(最大 ~5 秒。デバウンス 300ms + ALC unload/load)。
		const auto pumpUntilGeneration{ [&](int32_t target) {
			for (int i{ 0 }; i < 100 && host.GetAssemblyGeneration() < target; ++i)
			{
				std::this_thread::sleep_for(std::chrono::milliseconds(50));
				tick(0.1f);
			}
			return host.GetAssemblyGeneration();
		} };

		// --- 正常なリロード: 上書き(内容は同じでよい=watch イベントが目的)→ 世代が上がる。
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);
		ASSERT_EQ(pumpUntilGeneration(initialGeneration + 1), initialGeneration + 1)
			<< "ホットリロードが起きていない(watcher 不発 or ロード失敗)";

		// リロード後、記録から再生成された新インスタンスが動いている。
		const Quaternion afterReload{ RotationOf(world, id) };
		tick(0.1f);
		EXPECT_FALSE(NearlyEqual(afterReload, RotationOf(world, id)));

		// --- 壊れた DLL: リロードは中止され、**現用のスクリプトが動き続ける**(トランザクショナル)。
		{
			std::ofstream broken{ tempDll, std::ios::binary | std::ios::trunc };
			broken << "not a PE image";
		}
		const int32_t generationBeforeBroken{ host.GetAssemblyGeneration() };
		for (int i{ 0 }; i < 20; ++i) // デバウンス+数フレームぶん回す
		{
			std::this_thread::sleep_for(std::chrono::milliseconds(50));
			tick(0.1f);
		}
		EXPECT_EQ(host.GetAssemblyGeneration(), generationBeforeBroken)
			<< "壊れた DLL でロードが成立してしまった";
		const Quaternion afterBroken{ RotationOf(world, id) };
		tick(0.1f);
		EXPECT_FALSE(NearlyEqual(afterBroken, RotationOf(world, id)))
			<< "壊れた DLL で、動作中のスクリプトまで巻き添えで止まった";

		// --- 復旧: 正しい DLL を書き戻せば、次の watch で世代が上がる。
		std::filesystem::copy_file(sourceDll, tempDll, std::filesystem::copy_options::overwrite_existing);
		EXPECT_EQ(pumpUntilGeneration(generationBeforeBroken + 1), generationBeforeBroken + 1)
			<< "壊れた DLL のあと、正しいビルドで復旧できていない";

		host.Shutdown();
	}
}
