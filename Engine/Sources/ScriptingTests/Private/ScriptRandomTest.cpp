#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// C# ZnRandom の言語境界 golden(Docs/Design/Random.md §7)。期待値は CoreTests/RandomStreamTest.cpp と同じで、
// C# 側(SelfTest/RandomProbeScript.cs)が全チェックを走らせて transform.X = 通った数 / transform.Y = 総数 を書く。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.RandomProbeScript" };
	}

	TEST(ScriptRandomTest, CSharpZnRandomMatchesNativeGolden)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}
		{
			const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
			const EntityHandle id{ world.CreateEntity("random-probe") };
			Entity* entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent());
			sink->OnScriptAttached(id, StringView{ kProbeType }, {});
			scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });
			const auto& translation{ entity->FindComponentByType<TransformComponent>()->GetLocalTranslation() };
			const float passed{ translation.GetX() };
			const float total{ translation.GetY() };
			EXPECT_GT(total, 0.0f) << "プローブが走っていない";
			EXPECT_FLOAT_EQ(passed, total) << "C# ZnRandom の golden が C++ RandomStream と食い違う(" << passed << "/" << total << ")";
			sink->OnScriptDetached(id, StringView{ kProbeType });
		}
		host.Shutdown();
	}
}
