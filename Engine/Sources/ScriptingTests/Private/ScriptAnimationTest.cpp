#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Animation/WorldAnimationAttachment.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>

// C# Animation Controller 境界(AnimationModel.md §3-4)を実 CoreCLR 経由で検証する:
// スクリプト(AnimationProbeScript)が Play/Stop/SetRate/GetStatus と priority/stale の意味論を
// 一巡し、結果ビットフラグを自分の transform.X へ書く(期待値 127)。
// クリップは未解決の ResourceId 参照のまま(Play はハンドル即返し・解決は Gather=ここでは走らせない)。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.AnimationProbeScript" };
	}

	TEST(ScriptAnimationTest, ControllerBoundaryRoundTrip)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(ScriptHostDesc{}))
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		ResourceManager resources{};
		host.SetResourceManager(resources);

		// アニメーションアスペクト(tick 無し=ヘッドレス。コマンド適用の Gather はこのテストでは不要)。
		world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
		ASSERT_TRUE(world.Subsystems().Initialize());

		// 再生対象: SkinnedMeshComponent 持ち(=OnEntityReady で PoseState が作られ Play を受けられる)。
		const EntityHandle target{ world.CreateEntity("anim-target") };
		{
			Entity* const entity{ world.GetEntity(target) };
			entity->AddComponent(new TransformComponent{});
			entity->AddComponent(new SkinnedMeshComponent{});
			world.NotifyEntityReady(target);
		}

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle probe{ world.CreateEntity("anim-probe") };
			world.GetEntity(probe)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(probe, StringView{ kProbeType }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

			// 期待フラグ(AnimationProbeScript 側の定義):
			//  1=Play 即返し / 2=GetStatus(rate/startTime) / 4=低 priority 無視 / 8=置換で旧 stale
			//  16=SetRate 反映 / 32=Stop で stale / 64=不在 entity は無効ハンドル
			const TransformComponent* const transform{
				world.GetEntity(probe)->FindComponentByType<TransformComponent>() };
			ASSERT_NE(transform, nullptr);
			EXPECT_EQ(static_cast<int>(transform->GetLocalTranslation().GetX()), 127);

			sink->OnScriptDetached(probe, StringView{ kProbeType });
		}
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
