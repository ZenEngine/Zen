#include <ZnEngine/Entity/PlayWorldSetup.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>

#include <gtest/gtest.h>
#include <vector>

// 実行用 World の起動順(PopulatePlayWorld)の物理側回帰テスト(EngineTests/PlayWorldSetupTest の対)。
// 「複製 → サブシステム登録」の順だと WorldPhysicsAttachment が OnEntityReady を取り逃し、床もキャラクターも
// 結線されない(PIE で空中歩行)。ここでは結線数だけでなく「床に接地する」「停止→再 Play でも成立」まで見る。
namespace
{
	using namespace zen;

	struct Fixture final
	{
		World editor{};
		EntityHandle editorPlayer{};

		Fixture()
		{
			// 床(静的箱。上面 y=0)。
			{
				const EntityHandle floor{ editor.CreateEntity("floor") };
				Entity* const entity{ editor.GetEntity(floor) };
				auto* const transform{ new TransformComponent{} };
				transform->SetLocalTransform(Vector3f{ 0.0f, -0.5f, 0.0f },
					Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* const collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(Vector3f{ 10.0f, 0.5f, 10.0f });
				entity->AddComponent(collider);
			}
			// キャラクター(既定カプセル: radius 0.3 / halfHeight 0.6 → 接地時の中心 y=0.9)。
			editorPlayer = editor.CreateEntity("Player");
			{
				Entity* const entity{ editor.GetEntity(editorPlayer) };
				auto* const transform{ new TransformComponent{} };
				transform->SetLocalTransform(Vector3f{ 0.0f, 1.5f, 0.0f },
					Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				entity->AddComponent(new CharacterControllerComponent{});
			}
		}

		[[nodiscard]] static EntityHandle GameIdOf(const std::vector<EntityHandleRemap>& remap, const EntityHandle editorId)
		{
			for (const EntityHandleRemap& entry : remap)
			{
				if (entry.src == editorId) { return entry.dst; }
			}
			return EntityHandle::invalid();
		}
	};

	void RunOnePlaySession(Fixture& fixture)
	{
		World game{};
		const std::vector<EntityHandleRemap> remap{ PopulatePlayWorld(game, fixture.editor,
			[](World& world)
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し=Step() 手動駆動
				ASSERT_TRUE(world.Subsystems().Initialize());
			}) };
		game.Subsystems().BeginPlay();
		WorldPhysicsAttachment& physics{ game.Subsystems().GetRequired<WorldPhysicsAttachment>() };
		const EntityHandle player{ Fixture::GameIdOf(remap, fixture.editorPlayer) };
		ASSERT_FALSE(player == EntityHandle::invalid());
		ASSERT_EQ(physics.CharacterCount(), 1u) << "複製されたキャラクターが物理に結線されていない(起動順の退行)";
		// 移動のロジックはゲーム層(エンジンは与えた速度で解くだけ)= テストが重力を積分して落とす(標準の歩行と同じ式)。
		physics.SetPreStepCallback([&physics, player](const float dt)
			{
				WorldPhysicsAttachment::CharacterState state{};
				if (physics.TryGetCharacterState(player, state))
				{
					const float vertical{ state.groundState == PhysicsGroundState::OnGround
						? 0.0f : state.velocity.GetY() + physics.Physics().Gravity().GetY() * dt };
					(void)physics.SetCharacterVelocity(player, Vector3f{ 0.0f, vertical, 0.0f });
				}
			});

		for (int i = 0; i < 120; ++i) { physics.Step(1.0f / 60.0f); }

		PhysicsGroundState state{ PhysicsGroundState::InAir };
		ASSERT_TRUE(physics.TryGetCharacterGroundState(player, state));
		EXPECT_EQ(state, PhysicsGroundState::OnGround) << "床(複製された BoxCollider)に接地していない";
		const TransformComponent* const transform{ game.GetEntity(player)->FindComponentByType<TransformComponent>() };
		ASSERT_NE(transform, nullptr);
		EXPECT_NEAR(transform->GetLocalTranslation().GetY(), 0.9f, 0.1f); // 落下せず床の上で止まる

		game.Subsystems().EndPlay();
		game.Subsystems().Deinitialize();
	}
}

TEST(PlayWorldPhysicsTest, ClonedCharacterStandsOnClonedFloorAndReplayWorks)
{
	Fixture fixture{};
	RunOnePlaySession(fixture); // play
	RunOnePlaySession(fixture); // stop → 再 play
}

TEST(PlayWorldPhysicsTest, CloningBeforeSubsystemsBindsNothing)
{
	Fixture fixture{};
	World game{};
	(void)CloneWorld(fixture.editor, game);
	game.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
	ASSERT_TRUE(game.Subsystems().Initialize());
	game.Subsystems().BeginPlay();
	EXPECT_EQ(game.Subsystems().GetRequired<WorldPhysicsAttachment>().CharacterCount(), 0u);
	game.Subsystems().EndPlay();
	game.Subsystems().Deinitialize();
}
