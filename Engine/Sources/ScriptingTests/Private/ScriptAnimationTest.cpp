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
#include "ScriptTestManagedDirectory.h"

// C# Animation Controller 境界(AnimationModel.md §3-4)を実 CoreCLR 経由で検証する:
// スクリプト(AnimationProbeScript)が Play/Stop/SetRate/GetStatus と priority/stale の意味論を
// 一巡し、結果ビットフラグを自分の transform.X へ書く(期待値 127)。
// クリップは未解決の ResourceId 参照のまま(Play はハンドル即返し・解決は Gather=ここでは走らせない)。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.AnimationProbeScript" };
		constexpr char8_t kBlendProbeType[]{ u8"ZenManaged.SelfTest.BlendSpaceProbeScript" };

		/** アニメーションの添付と "anim-target" を用意し、probe を 1 フレーム回して probe の X(結果フラグ)を返す。 */
		[[nodiscard]] int RunProbe(const char8_t* probeType, bool& skipped)
		{
			World world{};
			TickScheduler scheduler{};
			ScriptHost host{ world, scheduler };
			if (!host.Initialize(zen::test::ScriptTestHostDesc()))
			{
				skipped = true;
				return 0;
			}
			ResourceManager resources{};
			host.SetResourceManager(resources);
			world.Subsystems().Register<WorldAnimationAttachment>(nullptr, resources);
			EXPECT_TRUE(world.Subsystems().Initialize());
			const EntityHandle target{ world.CreateEntity("anim-target") };
			{
				Entity* const entity{ world.GetEntity(target) };
				entity->AddComponent(new TransformComponent{});
				entity->AddComponent(new SkinnedMeshComponent{});
				world.NotifyEntityReady(target);
			}
			int flags{ 0 };
			{
				const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
				const EntityHandle probe{ world.CreateEntity("anim-probe") };
				world.GetEntity(probe)->AddComponent(new TransformComponent{});
				sink->OnScriptAttached(probe, StringView{ probeType }, {});
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
				flags = static_cast<int>(world.GetEntity(probe)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX());
				sink->OnScriptDetached(probe, StringView{ probeType });
			}
			world.Subsystems().Deinitialize();
			host.Shutdown();
			return flags;
		}
	}

	// ブレンドスペースの境界(Docs/Design/AnimBlendSpace.md §5)。期待フラグ(BlendSpaceProbeScript 側の定義):
	//  1=PlayBlendSpace 即返し+状態 / 2=資産未設定は引数の誤り(例外)/ 4=SetBlendParameter が native の目標値に届く
	//  8=クリップの Play と同じ priority 規則で置換 / 16=クリップのハンドルへの SetBlendParameter は例外
	TEST(ScriptAnimationTest, BlendSpaceBoundaryRoundTrip)
	{
		bool skipped{ false };
		const int flags{ RunProbe(kBlendProbeType, skipped) };
		if (skipped)
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		EXPECT_EQ(flags, 31);
	}

	TEST(ScriptAnimationTest, ControllerBoundaryRoundTrip)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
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
