#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnInput/InputSettings.h>

#include <gtest/gtest.h>

namespace
{
	using namespace zen;

	// アセット cook 相当の定義(Gameplay: Move=Key.D)を手組みして procedural に登録する。
	TResourcePtr<ResInputMappingContext> MakeContext(ResourceManager& resources, const char8_t* name, const Guid& id)
	{
		input::InputSettings settings{};
		settings.actions.push_back(input::InputActionDesc{ .name = u8"Move", .valueType = input::InputActionValueType::Axis2D });
		input::InputContextDesc context{};
		context.name = name;
		input::InputBindingDesc binding{};
		binding.actionName = u8"Move";
		EXPECT_TRUE(input::ParseControlId(u8"Key.D", binding.control));
		binding.triggers.push_back(input::InputTriggerDesc{ .kind = input::TriggerKind::Down, .actuationThreshold = 0.0f });
		context.bindings.push_back(binding);
		settings.contexts.push_back(std::move(context));

		ResInputMappingContext res{};
		res.SetSourceGuid(id);
		res.SetSettings(std::move(settings));
		return resources.AddProcedural(std::move(res));
	}
}

TEST(WorldInputAttachmentTest, BeginPlayActivatesComponentContextsPerPlayerAndEndPlayRemovesThem)
{
	ResourceManager resources{};
	input::PlayerInputRegistry registry{};
	ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 }), 0);
	ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x02 }), 1);

	const Guid gameplayId{ 0x10u, 0x20u };
	const Guid menuId{ 0x30u, 0x40u };
	const TResourcePtr<ResInputMappingContext> gameplay{ MakeContext(resources, u8"Gameplay", gameplayId) };
	const TResourcePtr<ResInputMappingContext> menu{ MakeContext(resources, u8"Menu", menuId) };
	ASSERT_TRUE(gameplay);
	ASSERT_TRUE(menu);

	World world{};
	world.Subsystems().Register<WorldInputAttachment>(&registry, &resources);
	ASSERT_TRUE(world.Subsystems().Initialize());

	// Player 0 のエンティティ: Gameplay。Player 1 のエンティティ: Menu。存在しない Player 5: 警告して無視。
	{
		const EntityHandle id{ world.CreateEntity("Player0") };
		Entity* const entity{ world.GetEntity(id) };
		entity->AddComponent(new TransformComponent{});
		auto* const component{ new PlayerInputComponent{} };
		component->SetPlayerIndex(0);
		component->Contexts().Add(gameplay);
		entity->AddComponent(component);
	}
	{
		const EntityHandle id{ world.CreateEntity("Player1") };
		Entity* const entity{ world.GetEntity(id) };
		entity->AddComponent(new TransformComponent{});
		auto* const component{ new PlayerInputComponent{} };
		component->SetPlayerIndex(1);
		component->Contexts().Add(menu);
		entity->AddComponent(component);
	}
	{
		const EntityHandle id{ world.CreateEntity("Nobody") };
		Entity* const entity{ world.GetEntity(id) };
		entity->AddComponent(new TransformComponent{});
		auto* const component{ new PlayerInputComponent{} };
		component->SetPlayerIndex(5);
		component->Contexts().Add(gameplay);
		entity->AddComponent(component);
	}

	WorldInputAttachment* const attachment{ world.Subsystems().Get<WorldInputAttachment>() };
	ASSERT_NE(attachment, nullptr);
	EXPECT_EQ(attachment->ActivatedCount(), 0u);

	world.Subsystems().BeginPlay();
	EXPECT_EQ(attachment->ActivatedCount(), 2u);
	EXPECT_TRUE(registry.Get(0)->Mappings().IsContextActive(gameplayId));
	EXPECT_FALSE(registry.Get(0)->Mappings().IsContextActive(menuId));
	EXPECT_TRUE(registry.Get(1)->Mappings().IsContextActive(menuId));
	EXPECT_TRUE(registry.Get(1)->Mappings().IsContextActive(u8"Menu")); // 名前でも引ける

	// 積んだコンテキストは評価に効く(Player 0 の D キー → Move.x)。
	input::InputSystem& system0{ registry.Get(0)->System() };
	system0.SetControlValue(input::ControlId::FromKey(Key::D), input::InputActionValue::Bool(true));
	system0.Tick(1.0f / 60.0f);
	EXPECT_FLOAT_EQ(system0.GetActionValue(u8"Move").x, 1.0f);

	// eject/possess 往復(DeactivateAll → ActivateDefaults)で既定として戻る。
	registry.Get(0)->Mappings().DeactivateAll();
	EXPECT_FALSE(registry.Get(0)->Mappings().IsContextActive(gameplayId));
	registry.Get(0)->Mappings().ActivateDefaults();
	EXPECT_TRUE(registry.Get(0)->Mappings().IsContextActive(gameplayId));

	world.Subsystems().EndPlay();
	EXPECT_EQ(attachment->ActivatedCount(), 0u);
	EXPECT_FALSE(registry.Get(0)->Mappings().IsContextActive(gameplayId));
	EXPECT_EQ(registry.Get(0)->Mappings().ContextCount(), 0u); // 取り除かれる(次の play で積み直す)
	EXPECT_EQ(registry.Get(1)->Mappings().ContextCount(), 0u);

	world.Subsystems().Deinitialize();
}
