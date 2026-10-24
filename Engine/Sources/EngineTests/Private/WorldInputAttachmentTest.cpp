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

#include <initializer_list>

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

namespace
{
	using namespace zen;

	EntityHandle MakeInputEntity(World& world, const char* name, const int32_t playerIndex,
		std::initializer_list<TResourcePtr<ResInputMappingContext>> contexts)
	{
		const EntityHandle id{ world.CreateEntity(name) };
		Entity* const entity{ world.GetEntity(id) };
		entity->AddComponent(new TransformComponent{});
		auto* const component{ new PlayerInputComponent{} };
		component->SetPlayerIndex(playerIndex);
		for (const TResourcePtr<ResInputMappingContext>& context : contexts)
		{
			component->Contexts().Add(context);
		}
		entity->AddComponent(component);
		return id;
	}
}

// Possess(GameFramework.md §4)の経路: play 中に湧いた Body を個別に結線/解除する。共有コンテキストは参照数で残る。
TEST(WorldInputAttachmentTest, BindEntityRefCountsSharedContextsAndUnbindRemovesOnlyLastReference)
{
	ResourceManager resources{};
	input::PlayerInputRegistry registry{};
	ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 }), 0);
	ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x02 }), 1);

	const Guid walkId{ 0x51u, 0x1u };
	const Guid driveId{ 0x52u, 0x1u };
	const Guid commonId{ 0x53u, 0x1u };
	const TResourcePtr<ResInputMappingContext> walk{ MakeContext(resources, u8"Walk", walkId) };
	const TResourcePtr<ResInputMappingContext> drive{ MakeContext(resources, u8"Drive", driveId) };
	const TResourcePtr<ResInputMappingContext> common{ MakeContext(resources, u8"Common", commonId) };

	World world{};
	world.Subsystems().Register<WorldInputAttachment>(&registry, &resources);
	ASSERT_TRUE(world.Subsystems().Initialize());
	WorldInputAttachment* const attachment{ world.Subsystems().Get<WorldInputAttachment>() };
	ASSERT_NE(attachment, nullptr);

	// Body Prefab 側の番号(=既定 0)ではなく Possess した参加者の番号(1)で積む。
	const EntityHandle walker{ MakeInputEntity(world, "Walker", 0, { walk, common }) };
	const EntityHandle vehicle{ MakeInputEntity(world, "Vehicle", 0, { drive, common }) };
	const EntityHandle prop{ world.CreateEntity("Prop") };
	world.GetEntity(prop)->AddComponent(new TransformComponent{});

	input::InputMappingSet& mappings{ registry.Get(1)->Mappings() };
	EXPECT_EQ(attachment->BindEntity(walker, 1), InputBindResult::Bound);
	EXPECT_EQ(attachment->BindEntity(walker, 1), InputBindResult::Bound); // 冪等(参照数は増えない)
	EXPECT_TRUE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(commonId));
	EXPECT_EQ(registry.Get(0)->Mappings().ContextCount(), 0u);
	EXPECT_EQ(attachment->BindEntity(prop, 1), InputBindResult::NoInputComponent);
	EXPECT_EQ(attachment->BindEntity(walker, 7), InputBindResult::Failed); // 存在しないプレイヤー(既存の結線は壊さない)
	EXPECT_TRUE(mappings.IsContextActive(walkId));

	// 乗り換え: 新を先に結線してから旧を外す。共通コンテキストは途切れない。
	EXPECT_EQ(attachment->BindEntity(vehicle, 1), InputBindResult::Bound);
	EXPECT_TRUE(attachment->UnbindEntity(walker));
	EXPECT_FALSE(attachment->UnbindEntity(walker));
	EXPECT_FALSE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(driveId));
	EXPECT_TRUE(mappings.IsContextActive(commonId));
	EXPECT_EQ(attachment->ActivatedCount(), 2u);

	// 別プレイヤーへの付け替え(同じエンティティを 0 番で結線し直す)。
	EXPECT_EQ(attachment->BindEntity(vehicle, 0), InputBindResult::Bound);
	EXPECT_EQ(mappings.ContextCount(), 0u);
	EXPECT_TRUE(registry.Get(0)->Mappings().IsContextActive(driveId));

	// 破棄済みの Body でも、結線はハンドルで覚えているので外せる(死亡後の後始末)。
	world.DestroyEntity(vehicle);
	world.FlushPendingDestroys();
	EXPECT_EQ(attachment->BindEntity(vehicle, 0), InputBindResult::Failed);
	EXPECT_TRUE(attachment->IsBound(vehicle));
	EXPECT_TRUE(attachment->UnbindEntity(vehicle));
	EXPECT_EQ(registry.Get(0)->Mappings().ContextCount(), 0u);
	EXPECT_EQ(attachment->ActivatedCount(), 0u);

	world.Subsystems().Deinitialize();
}

// レベル走査(BeginPlay)と Possess の結線が同じ参照数の上に乗る: 走査で積まれた Body を Possess して手放すと外れる。
TEST(WorldInputAttachmentTest, BeginPlayBindingIsReleasedByUnbindAndEndPlayClearsAll)
{
	ResourceManager resources{};
	input::PlayerInputRegistry registry{};
	ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 }), 0);

	const Guid walkId{ 0x61u, 0x1u };
	const Guid menuId{ 0x62u, 0x1u };
	const TResourcePtr<ResInputMappingContext> walk{ MakeContext(resources, u8"Walk", walkId) };
	const TResourcePtr<ResInputMappingContext> menu{ MakeContext(resources, u8"Menu", menuId) };

	World world{};
	world.Subsystems().Register<WorldInputAttachment>(&registry, &resources);
	ASSERT_TRUE(world.Subsystems().Initialize());
	WorldInputAttachment* const attachment{ world.Subsystems().Get<WorldInputAttachment>() };

	const EntityHandle placedBody{ MakeInputEntity(world, "PlacedBody", 0, { walk }) };
	(void)MakeInputEntity(world, "Experience", 0, { menu }); // 参加者の寿命で常に有効なコンテキスト

	world.Subsystems().BeginPlay();
	input::InputMappingSet& mappings{ registry.Get(0)->Mappings() };
	EXPECT_TRUE(attachment->IsBound(placedBody));
	EXPECT_TRUE(mappings.IsContextActive(walkId));
	EXPECT_EQ(attachment->BindEntity(placedBody, 0), InputBindResult::Bound); // Possess しても二重に積まない
	EXPECT_TRUE(attachment->UnbindEntity(placedBody));                        // 手放すと外れる(旧 Body の操作解除)
	EXPECT_FALSE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(menuId));

	// play 中に湧いた Body は EndPlay でまとめて降りる。
	const EntityHandle spawned{ MakeInputEntity(world, "Spawned", 0, { walk }) };
	EXPECT_EQ(attachment->BindEntity(spawned), InputBindResult::Bound);
	world.Subsystems().EndPlay();
	EXPECT_EQ(attachment->ActivatedCount(), 0u);
	EXPECT_FALSE(attachment->IsBound(spawned));
	EXPECT_EQ(mappings.ContextCount(), 0u);

	world.Subsystems().Deinitialize();
}
