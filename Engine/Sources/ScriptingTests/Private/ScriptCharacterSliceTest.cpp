#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Windows/WindowsWrapper.h> // GetModuleFileNameW(exe からリポジトリルートを導出)

#include <cmath>
#include <filesystem>
#include <memory>
#include "ScriptTestManagedDirectory.h"

// キャラ縦切り(AnimationModel.md §3-5)のゲームスクリプトを実 Game.dll(Sandbox.Game)で検証する:
// ThirdPersonCameraScript が対象("Player")を追従して規定のオービット位置へ自エンティティを置き、
// ThirdPersonCharacterScript が入力なし=静止で暴れない(位置不変・attach/Update 一巡がクラッシュしない)
// ことを C++ 側から観測する。入力(WASD/マウス)駆動の移動・アニメ遷移の目視確認はエディタ実行で行う。
// Game.dll 未ビルド環境では SKIP(dotnet build Samples/Sandbox/Scripts/Sandbox.Game.csproj)。
namespace zen::test
{
	namespace
	{
		[[nodiscard]] std::filesystem::path SandboxGameDll()
		{
			// テスト exe = <Engine>/binaries/win64/<config>/ → リポジトリルートへ 5 つ上がる。
			wchar_t exePath[MAX_PATH]{};
			GetModuleFileNameW(nullptr, exePath, MAX_PATH);
			const std::filesystem::path root{
				std::filesystem::path{ exePath }.parent_path().parent_path().parent_path().parent_path().parent_path() };
			return root / L"Samples" / L"Sandbox" / L"Binaries" / L"Managed" / L"Game.dll";
		}
	}

	TEST(ScriptCharacterSliceTest, CameraOrbitsTargetAndCharacterIsStableWithoutInput)
	{
		const std::filesystem::path gameDll{ SandboxGameDll() };
		if (!std::filesystem::exists(gameDll))
		{
			// サンプル(Samples/Sandbox)はリポジトリに含まれない(.gitignore)= 環境の事実なので SKIP。
			GTEST_SKIP() << "Game.dll がありません(dotnet build Samples/Sandbox/Scripts/Sandbox.Game.csproj)。";
		}

		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		ScriptHostDesc desc{ zen::test::ScriptTestHostDesc() };
		desc.gameAssemblyPath = gameDll.u8string();
		if (!host.Initialize(desc))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		ASSERT_GT(host.GetAssemblyGeneration(), 0); // Game.dll が実際にロードされた

		ResourceManager resources{};
		host.SetResourceManager(resources);
		world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
		ASSERT_TRUE(world.Subsystems().Initialize());

		// Player(キャラ): Transform + SkinnedMesh(アニメ対象)。
		const EntityHandle player{ world.CreateEntity("Player") };
		{
			Entity* const entity{ world.GetEntity(player) };
			entity->AddComponent(new TransformComponent{});
			entity->AddComponent(new SkinnedMeshComponent{});
			world.NotifyEntityReady(player);
		}
		// Camera: Transform + CameraComponent(CameraDirector の自動選択が拾う形)。
		const EntityHandle camera{ world.CreateEntity("Camera") };
		{
			Entity* const entity{ world.GetEntity(camera) };
			entity->AddComponent(new TransformComponent{});
			entity->AddComponent(new CameraComponent{});
			world.NotifyEntityReady(camera);
		}

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			sink->OnScriptAttached(player, StringView{ u8"Game.ThirdPersonCharacterScript" }, {});
			sink->OnScriptAttached(camera, StringView{ u8"Game.ThirdPersonCameraScript" }, {});

			for (uint64_t frame = 1; frame <= 3; ++frame)
			{
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = frame });
			}

			// カメラ: 既定(yaw=0, pitch=-15°, distance=4, pivotHeight=1.4)のオービット位置。
			// forward = pitch -15° で -Z を回した向き → position = pivot - forward * distance。
			const float pitch{ -15.0f * 3.14159265f / 180.0f };
			const float expectedY{ 1.4f + 4.0f * std::sin(-pitch) };
			const float expectedZ{ 4.0f * std::cos(pitch) };
			const TransformComponent* const cameraTransform{
				world.GetEntity(camera)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(cameraTransform, nullptr);
			EXPECT_NEAR(cameraTransform->GetLocalTranslation().GetX(), 0.0f, 1e-3f);
			EXPECT_NEAR(cameraTransform->GetLocalTranslation().GetY(), expectedY, 1e-3f);
			EXPECT_NEAR(cameraTransform->GetLocalTranslation().GetZ(), expectedZ, 1e-3f);

			// キャラ: 入力なし=静止(位置不変。閾値分類は idle に落ち、暴走しない)。
			const TransformComponent* const playerTransform{
				world.GetEntity(player)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(playerTransform, nullptr);
			EXPECT_NEAR(playerTransform->GetLocalTranslation().GetX(), 0.0f, 1e-5f);
			EXPECT_NEAR(playerTransform->GetLocalTranslation().GetY(), 0.0f, 1e-5f);
			EXPECT_NEAR(playerTransform->GetLocalTranslation().GetZ(), 0.0f, 1e-5f);

			sink->OnScriptDetached(player, StringView{ u8"Game.ThirdPersonCharacterScript" });
			sink->OnScriptDetached(camera, StringView{ u8"Game.ThirdPersonCameraScript" });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
