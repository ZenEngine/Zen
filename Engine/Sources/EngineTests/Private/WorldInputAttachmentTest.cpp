// WorldInputAttachment(Docs/Design/Input.md「調停者」): PlayerInputComponent の要求を Ready で宣言し、Play の活性と
// 操作者(Possess / AttachInput)の割り当てが 1 つの調停者(InputArbiter)の上で畳まれることを固定する。持ち主は割り当てだけが決める。
#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnInput/InputArbiter.h>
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

	struct InputWorld final
	{
		ResourceManager resources{};
		input::PlayerInputRegistry registry{};
		input::InputArbiter arbiter{ registry };
		World world{};
		WorldInputAttachment* attachment{ nullptr };

		InputWorld()
		{
			(void)registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
			(void)registry.Add(input::PlayerInputDesc{ .keyboardMouse = false, .gamepadMask = 0x02 });
			world.Subsystems().Register<WorldInputAttachment>(&arbiter, &resources);
			(void)world.Subsystems().Initialize();
			attachment = world.Subsystems().Get<WorldInputAttachment>();
		}
		~InputWorld() { world.Subsystems().Deinitialize(); }

		/** PlayerInputComponent 付きの Entity を Ready まで(結線は同期点で)。 */
		EntityHandle MakeInputEntity(const char* name, std::initializer_list<TResourcePtr<ResInputMappingContext>> contexts)
		{
			const EntityHandle id{ world.CreateEntity(name) };
			Entity* const entity{ world.GetEntity(id) };
			entity->AddComponent(new TransformComponent{});
			auto* const component{ new PlayerInputComponent{} };
			for (const TResourcePtr<ResInputMappingContext>& context : contexts)
			{
				component->Contexts().Add(context);
			}
			entity->AddComponent(component);
			world.NotifyEntityReady(id);
			attachment->ProcessBindRequests();
			return id;
		}

		[[nodiscard]] input::InputMappingSet& Mappings(const int32_t player) { return registry.Get(player)->Mappings(); }
	};
}

// Ready で要求(積まれない)、割り当ててから BeginPlay で積まれ(存在しないプレイヤーは失敗)、評価に効き、EndPlay で全部降りて割り当ても捨てる。
TEST(WorldInputAttachmentTest, AssignedClaimsActivateOnBeginPlayAndEndPlayDropsThem)
{
	InputWorld w{};
	const Guid gameplayId{ 0x10u, 0x20u };
	const Guid menuId{ 0x30u, 0x40u };
	const TResourcePtr<ResInputMappingContext> gameplay{ MakeContext(w.resources, u8"Gameplay", gameplayId) };
	const TResourcePtr<ResInputMappingContext> menu{ MakeContext(w.resources, u8"Menu", menuId) };
	ASSERT_TRUE(gameplay);
	ASSERT_TRUE(menu);

	const EntityHandle player0{ w.MakeInputEntity("Player0", { gameplay }) };
	const EntityHandle player1{ w.MakeInputEntity("Player1", { menu }) };
	const EntityHandle nobody{ w.MakeInputEntity("Nobody", { gameplay }) };
	EXPECT_TRUE(w.attachment->IsBound(player0)); // 要求はある(編集中でも)
	EXPECT_FALSE(w.attachment->IsActive(player0)); // 持ち主が居ない
	EXPECT_EQ(w.attachment->AssignPlayer(player0, 0), InputBindResult::Bound);
	EXPECT_EQ(w.attachment->AssignPlayer(player1, 1), InputBindResult::Bound);
	EXPECT_EQ(w.attachment->AssignPlayer(nobody, 5), InputBindResult::Failed); // 存在しないプレイヤー
	EXPECT_FALSE(w.attachment->IsActive(player0)); // 供給元が非活性(編集中)
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);

	w.world.Subsystems().BeginPlay();
	EXPECT_EQ(w.attachment->ActivatedCount(), 2u);
	EXPECT_TRUE(w.attachment->IsActive(player0));
	EXPECT_FALSE(w.attachment->IsActive(nobody));
	EXPECT_TRUE(w.Mappings(0).IsContextActive(gameplayId));
	EXPECT_FALSE(w.Mappings(0).IsContextActive(menuId));
	EXPECT_TRUE(w.Mappings(1).IsContextActive(menuId));
	EXPECT_TRUE(w.Mappings(1).IsContextActive(u8"Menu")); // 名前でも引ける

	// 積んだコンテキストは評価に効く(Player 0 の D キー → Move.x)。
	input::InputSystem& system0{ w.registry.Get(0)->System() };
	system0.SetControlValue(input::ControlId::FromKey(Key::D), input::InputActionValue::Bool(true));
	system0.Tick(1.0f / 60.0f);
	EXPECT_FLOAT_EQ(system0.GetActionValue(u8"Move").x, 1.0f);

	// eject/possess 往復(DeactivateAll → ActivateDefaults)で既定として戻る。
	w.Mappings(0).DeactivateAll();
	EXPECT_FALSE(w.Mappings(0).IsContextActive(gameplayId));
	w.Mappings(0).ActivateDefaults();
	EXPECT_TRUE(w.Mappings(0).IsContextActive(gameplayId));

	w.world.Subsystems().EndPlay();
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);
	EXPECT_FALSE(w.attachment->IsActive(player0));
	EXPECT_EQ(w.Mappings(0).ContextCount(), 0u); // 取り除かれる
	EXPECT_EQ(w.Mappings(1).ContextCount(), 0u);

	// 再開: 割り当ては捨てられている(持ち主は操作者が決め直す)。
	w.world.Subsystems().BeginPlay();
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);
	EXPECT_FALSE(w.attachment->IsActive(player0));
	w.world.Subsystems().EndPlay();
}

// Possess(GameFramework.md §7)の経路: play 中に湧いた Body は AssignPlayer まで積まれず、共有コンテキストは参照数で残り、破棄で降りる。
TEST(WorldInputAttachmentTest, AssignPlayerRefCountsSharedContextsAndDestroyReleases)
{
	InputWorld w{};
	const Guid walkId{ 0x51u, 0x1u };
	const Guid driveId{ 0x52u, 0x1u };
	const Guid commonId{ 0x53u, 0x1u };
	const TResourcePtr<ResInputMappingContext> walk{ MakeContext(w.resources, u8"Walk", walkId) };
	const TResourcePtr<ResInputMappingContext> drive{ MakeContext(w.resources, u8"Drive", driveId) };
	const TResourcePtr<ResInputMappingContext> common{ MakeContext(w.resources, u8"Common", commonId) };
	w.world.Subsystems().BeginPlay();

	const EntityHandle walker{ w.MakeInputEntity("Walker", { walk, common }) };
	const EntityHandle vehicle{ w.MakeInputEntity("Vehicle", { drive, common }) };
	const EntityHandle prop{ w.world.CreateEntity("Prop") };
	w.world.GetEntity(prop)->AddComponent(new TransformComponent{});
	w.world.NotifyEntityReady(prop);
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u); // Ready だけでは積まれない
	EXPECT_FALSE(w.attachment->IsActive(walker));

	input::InputMappingSet& mappings{ w.Mappings(1) };
	EXPECT_EQ(w.attachment->AssignPlayer(walker, 1), InputBindResult::Bound);
	EXPECT_EQ(w.attachment->AssignPlayer(walker, 1), InputBindResult::Bound); // 冪等(参照数は増えない)
	EXPECT_TRUE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(commonId));
	EXPECT_EQ(w.Mappings(0).ContextCount(), 0u);
	EXPECT_EQ(w.attachment->AssignPlayer(prop, 1), InputBindResult::NoInputComponent);
	EXPECT_EQ(w.attachment->AssignPlayer(walker, 7), InputBindResult::Failed); // 存在しないプレイヤー(既存の割り当ては壊さない)
	EXPECT_TRUE(mappings.IsContextActive(walkId));
	EXPECT_EQ(w.attachment->AssignPlayer(EntityHandle{}, 1), InputBindResult::Failed); // 居ない Entity

	// 乗り換え: 新を先に割り当ててから旧を手放す。共通コンテキストは途切れない。
	EXPECT_EQ(w.attachment->AssignPlayer(vehicle, 1), InputBindResult::Bound);
	EXPECT_TRUE(w.attachment->ReleasePlayer(walker));
	EXPECT_FALSE(w.attachment->IsActive(walker));
	EXPECT_FALSE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(driveId));
	EXPECT_TRUE(mappings.IsContextActive(commonId));
	EXPECT_EQ(w.attachment->ActivatedCount(), 2u);

	// 別プレイヤーへの付け替え(同じエンティティを 0 番で)。
	EXPECT_EQ(w.attachment->AssignPlayer(vehicle, 0), InputBindResult::Bound);
	EXPECT_EQ(mappings.ContextCount(), 0u);
	EXPECT_TRUE(w.Mappings(0).IsContextActive(driveId));

	// 破棄 = 要求が消えて降りる(死亡後の後始末は不要。Release は要求が無いので false)。
	w.world.DestroyEntity(vehicle);
	w.world.FlushPendingDestroys();
	EXPECT_FALSE(w.attachment->IsActive(vehicle));
	EXPECT_EQ(w.attachment->AssignPlayer(vehicle, 0), InputBindResult::Failed);
	EXPECT_FALSE(w.attachment->ReleasePlayer(vehicle));
	EXPECT_EQ(w.Mappings(0).ContextCount(), 0u);
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);
	w.world.Subsystems().EndPlay();
}

// 参加者の寿命で持つ文脈(Experience / メニュー)と Body の文脈が同じプレイヤーに乗る: Body を手放しても参加者の分は残る。
TEST(WorldInputAttachmentTest, ReleasingBodyKeepsParticipantContexts)
{
	InputWorld w{};
	const Guid walkId{ 0x61u, 0x1u };
	const Guid menuId{ 0x62u, 0x1u };
	const TResourcePtr<ResInputMappingContext> walk{ MakeContext(w.resources, u8"Walk", walkId) };
	const TResourcePtr<ResInputMappingContext> menu{ MakeContext(w.resources, u8"Menu", menuId) };

	const EntityHandle body{ w.MakeInputEntity("Body", { walk }) };
	const EntityHandle experience{ w.MakeInputEntity("Experience", { menu }) };
	w.world.Subsystems().BeginPlay();
	EXPECT_EQ(w.attachment->AssignPlayer(experience, 0), InputBindResult::Bound); // GameSession.AttachInput 相当
	EXPECT_EQ(w.attachment->AssignPlayer(body, 0), InputBindResult::Bound);       // Possess 相当
	input::InputMappingSet& mappings{ w.Mappings(0) };
	EXPECT_TRUE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(menuId));
	EXPECT_EQ(w.attachment->ActivatedCount(), 2u);

	EXPECT_TRUE(w.attachment->ReleasePlayer(body)); // 手放すと Body の分だけ降りる
	EXPECT_FALSE(mappings.IsContextActive(walkId));
	EXPECT_TRUE(mappings.IsContextActive(menuId));
	EXPECT_TRUE(w.attachment->IsActive(experience));

	w.world.Subsystems().EndPlay();
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);
	EXPECT_FALSE(w.attachment->IsActive(experience));
	EXPECT_EQ(mappings.ContextCount(), 0u);
}

// コンポーネントの変更(文脈の追加)は同期点で要求を作り直し、割り当て(Possess)は保つ。最後の部品が外れれば要求は消える。
TEST(WorldInputAttachmentTest, ComponentChangeRebindsClaimKeepingAssignment)
{
	InputWorld w{};
	const Guid walkId{ 0x71u, 0x1u };
	const Guid commonId{ 0x72u, 0x1u };
	const TResourcePtr<ResInputMappingContext> walk{ MakeContext(w.resources, u8"Walk", walkId) };
	const TResourcePtr<ResInputMappingContext> common{ MakeContext(w.resources, u8"Common", commonId) };
	w.world.Subsystems().BeginPlay();

	const EntityHandle body{ w.MakeInputEntity("Body", { walk }) };
	EXPECT_EQ(w.attachment->AssignPlayer(body, 1), InputBindResult::Bound);
	EXPECT_TRUE(w.Mappings(1).IsContextActive(walkId));

	PlayerInputComponent* const component{ w.world.GetEntity(body)->FindComponentByType<PlayerInputComponent>() };
	component->AddContext(common);
	EXPECT_FALSE(w.Mappings(1).IsContextActive(commonId)); // 同期点まで反映されない
	w.attachment->ProcessBindRequests();
	EXPECT_TRUE(w.Mappings(1).IsContextActive(walkId));
	EXPECT_TRUE(w.Mappings(1).IsContextActive(commonId));
	EXPECT_EQ(w.attachment->ActivatedCount(), 2u);

	// 最後の PlayerInputComponent を外す = 要求が消える。
	w.world.GetEntity(body)->DestroyComponent(component->GetComponentHandle());
	w.world.FlushPendingDestroys();
	w.attachment->ProcessBindRequests();
	EXPECT_FALSE(w.attachment->IsActive(body));
	EXPECT_EQ(w.attachment->ActivatedCount(), 0u);
	w.world.Subsystems().EndPlay();
}
