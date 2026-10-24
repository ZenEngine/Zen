#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Assets/ResEffect.h>
#include <ZnEngine/Components/EffectComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnScripting/ScriptHost.h>
#include <gtest/gtest.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// C# の Effect サービス(Spawn / SetInput / Stop。interop v25)を実 CoreCLR 経由で検証する(Docs/Design/EffectSystem.md §7)。
// 描画(EffectFeature)は無い = コンポーネントに載った値(資産参照・Input の上書き・Playing)を World で観測する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.EffectProbeScript" };
		constexpr Guid kEffectGuid{ 0xEF, 0x1 }; // C# EffectProbeScript.EffectRef と一致

		[[nodiscard]] const EffectInputValue* FindInput(const EffectComponent& effect, const char8_t* name)
		{
			const uint32_t hash{ ResEffect::InputNameHash(name) };
			for (const EffectInputValue& input : effect.GetInputs())
			{
				if (input.nameHash == hash)
				{
					return &input;
				}
			}
			return nullptr;
		}
	}

	TEST(ScriptEffectTest, ScriptSpawnsEffectSetsInputsAndStops)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle scriptEntity{ world.CreateEntity("effect-driver") };
		sink->OnScriptAttached(scriptEntity, StringView{ kProbeType }, {});
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 1 });

		// 1 フレーム目: Transform + EffectComponent を持つ "effect" が位置 (1,2,3) に居る。
		Entity* spawned{ nullptr };
		for (const EntityHandle rootId : world.Roots())
		{
			Entity* root{ world.GetEntity(rootId) };
			if (root != nullptr && root->GetName() == "effect")
			{
				spawned = root;
			}
		}
		ASSERT_NE(spawned, nullptr);
		const TransformComponent* transform{ spawned->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetX(), 1.0f);
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetY(), 2.0f);
		EXPECT_FLOAT_EQ(transform->GetLocalTranslation().GetZ(), 3.0f);

		EffectComponent* effect{ spawned->FindComponentByType<EffectComponent>() };
		ASSERT_NE(effect, nullptr);
		EXPECT_EQ(effect->GetEffect().GetResourceId(), kEffectGuid);
		EXPECT_TRUE(effect->GetPlaying());

		const EffectInputValue* strength{ FindInput(*effect, u8"Strength") };
		ASSERT_NE(strength, nullptr);
		EXPECT_EQ(strength->kind, EffectInputKind::Float);
		EXPECT_FLOAT_EQ(strength->AsFloat(0), 0.25f);
		const EffectInputValue* tint{ FindInput(*effect, u8"Tint") };
		ASSERT_NE(tint, nullptr);
		EXPECT_FLOAT_EQ(tint->AsFloat(0), 1.0f);
		EXPECT_FLOAT_EQ(tint->AsFloat(3), 4.0f);
		// 整数は float を通らない(16777217 は float だと 16777216 に丸まる)。
		const EffectInputValue* count{ FindInput(*effect, u8"Count") };
		ASSERT_NE(count, nullptr);
		EXPECT_EQ(count->kind, EffectInputKind::Int);
		EXPECT_EQ(static_cast<int32_t>(count->bits[0]), 16777217);
		const EffectInputValue* mask{ FindInput(*effect, u8"Mask") };
		ASSERT_NE(mask, nullptr);
		EXPECT_EQ(mask->kind, EffectInputKind::Uint);
		EXPECT_EQ(mask->bits[0], 0xFFFFFFFFu);
		EXPECT_EQ(effect->GetInputs().size(), 4u);
		EXPECT_EQ(effect->GetInputVersion(), 4u);

		// 2 フレーム目: Stop(CompleteAndFade)= Entity は残り、Playing だけが落ちる。
		scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = 2 });
		EXPECT_FALSE(effect->GetPlaying());

		sink->OnScriptDetached(scriptEntity, StringView{ kProbeType });
		host.Shutdown();
	}
}
