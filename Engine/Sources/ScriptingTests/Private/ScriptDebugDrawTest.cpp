#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnRenderCore/DebugDraw.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// World を最初に受けるデバッグ描画の C# 境界(interop v41: WorldContext / DebugDraw。Docs/Design/DebugDraw.md)の実 CoreCLR 往復:
// C++ が World に描画シーンのキュー役を付け、DebugDrawProbeScript が Component / Entity を World として渡して積む。
// 線がそのキューに載ること(形の分解・秒・深度の指定)と、無効・知らない World・キューの外れた World では積まないことを見る。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.DebugDrawProbeScript" };

		int32_t ReadFlags(World& world, const EntityHandle reporter)
		{
			const TransformComponent* const transform{ world.GetEntity(reporter)->FindComponentByType<TransformComponent>() };
			return transform != nullptr ? static_cast<int32_t>(transform->GetLocalTranslation().GetX()) : -1;
		}
	}

	TEST(ScriptDebugDrawTest, ScriptDrawsIntoItsWorldsQueueOnly)
	{
		DebugDrawQueue lines{}; // world の描画シーンのキュー役(world より長生き)
		World world{};
		World otherWorld{}; // 別の World(プレビュー役)。スクリプトからは届かない
		DebugDrawQueue otherLines{};
		otherWorld.SetDebugDrawSink(&otherLines);
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		world.SetDebugDrawSink(&lines);

		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle reporter{ world.CreateEntity("debug-draw-reporter") };
			world.GetEntity(reporter)->AddComponent(new TransformComponent{});
			sink->OnScriptAttached(reporter, StringView{ kProbeType }, {});

			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
			// 1|2|4|8|16|32 = 63(内訳は DebugDrawProbeScript のコメント)。
			EXPECT_EQ(ReadFlags(world, reporter), 63);

			// 線 1 + 球 24×3 + 箱 12 + 矢印 5 = 90 本。先頭の線は 2 秒・深度テスト無し・赤。
			ASSERT_EQ(lines.Segments().Num(), 90u);
			const DebugLineSegment& first{ lines.Segments()[0] };
			EXPECT_FLOAT_EQ(first.b.GetY(), 2.0f);
			EXPECT_FLOAT_EQ(first.secondsRemaining, 2.0f);
			EXPECT_FALSE(first.depthTest);
			EXPECT_FLOAT_EQ(first.color.GetR(), 1.0f);
			EXPECT_FLOAT_EQ(first.color.GetG(), 0.0f);
			EXPECT_TRUE(lines.Segments()[1].depthTest); // 既定は深度テストあり
			EXPECT_EQ(otherLines.Segments().Num(), 0u); // 別の World へは出ない

			// 描画の添付が外れた World へは積まない(2 回目の Update は false を見る)。
			world.SetDebugDrawSink(nullptr);
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 2 });
			EXPECT_EQ(ReadFlags(world, reporter), 127);
			EXPECT_EQ(lines.Segments().Num(), 90u);

			sink->OnScriptDetached(reporter, StringView{ kProbeType });
		}
		host.Shutdown();
	}
}
