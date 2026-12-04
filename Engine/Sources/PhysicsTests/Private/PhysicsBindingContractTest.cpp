#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Misc/Guid.h>
#include <gtest/gtest.h>

#include <cmath>
#include <cstdint>

// 結線層の契約を物理に敷いた結果(Docs/Design/ComponentBinding.md §4.4 / §5):
//  - Ready 後の Added は同期点(Step の先頭)で結線される(即時結線しない = 初期値で結線しない)
//  - 結線済みのプロパティ変更: 質量・摩擦・反発・Interpolate は Live(作り直さない)、形状・運動種別・スケールは Rebind
//  - Dynamic の Rebind は**物理の**姿勢・速度・表示履歴から(Transform の補間値へ巻き戻らない)
//  - Static は常に Transform から(位置の編集が結線に残る)
//  - Ready 前の Added / Changed は捨てる。遅延破棄の Add → DestroyComponent は同期点で 1 回結線され、flush で解除される
namespace zen::test
{
	namespace
	{
		constexpr float kH{ 1.0f / 60.0f };
		constexpr float kShort{ 1.0f / 240.0f }; // 歩を進めない(余りだけ増える)フレーム

		struct BindingWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };

			BindingWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
			}
			~BindingWorld() { world.Subsystems().Deinitialize(); }

			/** 上面 y=0 の静的な床(Transform + BoxCollider。RigidBody 無し = Static)。 */
			EntityHandle SpawnFloor(const Quaternion& rotation = Quaternion::Identity)
			{
				const EntityHandle id{ world.CreateEntity("Floor") };
				Entity* entity{ world.GetEntity(id) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(Vector3f{ 0.0f, -1.0f, 0.0f }, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(Vector3f{ 50.0f, 1.0f, 50.0f });
				entity->AddComponent(collider);
				world.NotifyEntityReady(id);
				return id;
			}

			/** Transform + BoxCollider(半辺 half)+ RigidBody(dynamic なら Dynamic)。 */
			EntityHandle SpawnBox(const char* name, const Vector3f& position, const Vector3f& half, const bool dynamic,
				const EntityHandle parent = EntityHandle{})
			{
				const EntityHandle id{ world.CreateEntity(name) };
				if (!(parent == EntityHandle{}))
				{
					(void)world.SetParent(id, parent);
				}
				Entity* entity{ world.GetEntity(id) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(half);
				entity->AddComponent(collider);
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(dynamic ? PhysicsBodyMotion::Dynamic : PhysicsBodyMotion::Static);
				entity->AddComponent(rigidBody);
				world.NotifyEntityReady(id);
				return id;
			}

			[[nodiscard]] Vector3f BodyPosition(const EntityHandle id) const
			{
				Vector3f position{};
				Quaternion rotation{};
				EXPECT_TRUE(physics->TryGetBodyPose(id, position, rotation));
				return position;
			}
			[[nodiscard]] Vector3f ShownPosition(const EntityHandle id) { return ComputeWorldTransform(world, id).translation; }
			void Run(const uint32_t steps)
			{
				for (uint32_t i{ 0 }; i < steps; ++i) { physics->Step(kH); }
			}
		};

		void ExpectNear(const Vector3f& actual, const Vector3f& expected, const float tol)
		{
			EXPECT_NEAR(actual.GetX(), expected.GetX(), tol);
			EXPECT_NEAR(actual.GetY(), expected.GetY(), tol);
			EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tol);
		}
	}

	/** Ready は同期点(Step の先頭)で結線される。Ready 済み Entity へ後から足した部品も次の同期点で、適用済みの値で結線される。 */
	TEST(PhysicsBindingContractTest, LateAddBindsAtNextSyncPointWithAppliedValues)
	{
		BindingWorld w{};
		(void)w.SpawnFloor();
		const EntityHandle id{ w.world.CreateEntity("later") };
		auto* transform{ new TransformComponent{} };
		transform->SetLocalTransform(Vector3f{ 0.0f, 3.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		w.world.GetEntity(id)->AddComponent(transform);
		w.world.NotifyEntityReady(id);
		EXPECT_EQ(w.physics->BindingCount(), 0u) << "Ready の時点では結線しない(床も)";
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindingCount(), 1u) << "同期点で床が結線される";
		EXPECT_FALSE(w.physics->IsBound(id)) << "Transform だけの Entity は結線なし(NotNeeded)";

		// Ready 後に剛体の部品を足し、プロパティ(反発 0.9)を Added の**後**に設定する(cooked / エディタの順)。
		auto* collider{ new BoxColliderComponent{} };
		collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
		w.world.GetEntity(id)->AddComponent(collider);
		auto* rigidBody{ new RigidBodyComponent{} };
		w.world.GetEntity(id)->AddComponent(rigidBody);
		rigidBody->SetRestitution(0.9f);
		Vector3f position{};
		Quaternion rotation{};
		EXPECT_FALSE(w.physics->TryGetBodyPose(id, position, rotation)) << "Added の時点では結線しない";
		const uint64_t bindsBefore{ w.physics->BindCallCount() };
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore + 1u) << "Added + 変更 = 1 回の Bind";
		EXPECT_TRUE(w.physics->TryGetBodyPose(id, position, rotation)) << "同期点で結線";
		EXPECT_EQ(w.physics->BindingCount(), 2u);

		// 反発 0.9 で結線されている(初期値 0 で即時結線していれば跳ねない): 床に着いた後に再び上がる。
		float lowest{ 10.0f };
		float reboundHeight{ 0.0f };
		for (uint32_t i{ 0 }; i < 180; ++i)
		{
			w.physics->Step(kH);
			const float y{ w.BodyPosition(id).GetY() };
			lowest = (std::min)(lowest, y);
			if (lowest < 0.7f)
			{
				reboundHeight = (std::max)(reboundHeight, y);
			}
		}
		EXPECT_GT(reboundHeight, 1.0f) << "反発 0.9 なら着地後に 0.5 m 以上跳ね上がる(初期値 0 なら跳ねない)";
	}

	/** 質量・摩擦・反発・Interpolate は Live: 作り直さず(Bind 回数不変・姿勢が飛ばない)、値はその場で効く。 */
	TEST(PhysicsBindingContractTest, LivePropertyUpdatesKeepBodyAndTakeEffect)
	{
		BindingWorld w{};
		// 20° の斜面(摩擦 0.5 なら止まる: tan 20° = 0.36 < 0.5。摩擦 0 なら滑る)。
		(void)w.SpawnFloor(Quaternion::FromRotationZ(Math::DegreesToRadians(20.0f)));
		const EntityHandle box{ w.SpawnBox("box", Vector3f{ 0.0f, 1.5f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		w.Run(180); // 着地して止まる
		const Vector3f rest{ w.BodyPosition(box) };
		w.Run(60);
		ExpectNear(w.BodyPosition(box), rest, 0.02f);
		RigidBodyComponent* rigidBody{ w.world.GetEntity(box)->FindComponentByType<RigidBodyComponent>() };
		const uint64_t bindsBefore{ w.physics->BindCallCount() };

		// 摩擦 0 → 滑り出す。Bind は呼ばれない(Live)。
		rigidBody->SetFriction(0.0f);
		w.physics->Step(0.0f); // 同期点だけ(歩は進めない)
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore) << "摩擦は Live(作り直さない)";
		ExpectNear(w.BodyPosition(box), rest, 1e-4f); // その場更新で姿勢は動かない
		w.Run(120);
		EXPECT_GT((w.BodyPosition(box) - rest).Length(), 0.5f) << "摩擦 0 の箱は 20° の斜面を滑り出す";

		// Interpolate = false → 次の短いフレームで Transform = 物理の姿勢(作り直さない)。
		rigidBody->SetInterpolate(false);
		w.physics->Step(kShort);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore);
		ExpectNear(w.ShownPosition(box), w.BodyPosition(box), 1e-4f); // Interpolate=false は最新の歩をそのまま
		rigidBody->SetInterpolate(true);
		w.physics->Step(kShort);
		EXPECT_GT((w.ShownPosition(box) - w.BodyPosition(box)).Length(), 1e-4f) << "On に戻すと補間(最新の歩より後ろ)";

		// 質量・反発の変更も作り直さない。
		rigidBody->SetMassKg(5.0f);
		rigidBody->SetRestitution(0.3f);
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore);
		EXPECT_EQ(w.physics->BindingCount(), 2u);
	}

	/** 形状の変更は Rebind。Dynamic は作り直し前の**物理の**姿勢と速度から続き(Transform の補間値へ巻き戻らない)、新しい形状が効く。 */
	TEST(PhysicsBindingContractTest, RebindKeepsPhysicsStateAndAppliesNewShape)
	{
		BindingWorld w{};
		(void)w.SpawnFloor();
		const EntityHandle box{ w.SpawnBox("box", Vector3f{ 0.0f, 20.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		w.Run(30);                 // 落下中
		w.physics->Step(kShort);   // 余りを作る = Transform(補間値)が物理より後ろ
		const Vector3f physicsBefore{ w.BodyPosition(box) };
		const Vector3f shownBefore{ w.ShownPosition(box) };
		ASSERT_LT(physicsBefore.GetY(), shownBefore.GetY() - 1e-4f) << "前提: 落下中は補間値(Transform)が物理より後ろ = 高い位置";
		// 速度の推定: 直前の歩の変位。
		const Vector3f previousStep{ physicsBefore };
		w.physics->Step(kH);
		const Vector3f velocityBefore{ (w.BodyPosition(box) - previousStep) / kH };

		BoxColliderComponent* collider{ w.world.GetEntity(box)->FindComponentByType<BoxColliderComponent>() };
		const uint64_t bindsBefore{ w.physics->BindCallCount() };
		const Vector3f physicsAtRebind{ w.BodyPosition(box) };
		collider->SetHalfExtents(Vector3f{ 1.0f, 1.0f, 1.0f }); // 形状 = Rebind
		w.physics->Step(0.0f);                                   // 同期点だけ
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore + 1u) << "形状の変更は作り直し";
		ExpectNear(w.BodyPosition(box), physicsAtRebind, 1e-4f); // 作り直し前の物理の姿勢から続く(Transform へ巻き戻らない)
		w.physics->Step(kH);
		const Vector3f velocityAfter{ (w.BodyPosition(box) - physicsAtRebind) / kH };
		EXPECT_NEAR(velocityAfter.GetY(), velocityBefore.GetY() - 9.81f * kH, 0.2f) << "速度が連続(重力 1 歩分だけ変わる)";

		// 新しい形状(半辺 1)で床に当たる: 静止高さが 0.5 → 1.0 になる。
		w.Run(400);
		EXPECT_NEAR(w.BodyPosition(box).GetY(), 1.0f, 0.05f) << "半辺 1 の箱の静止高さ";
	}

	/** Static コライダーの位置とスケールを同時に編集 → Rebind 後の物理の姿勢は編集した位置(保存した物理姿勢ではない)。位置だけなら Live。 */
	TEST(PhysicsBindingContractTest, StaticEditKeepsEditedPositionAndMoveIsLive)
	{
		BindingWorld w{};
		const EntityHandle wall{ w.SpawnBox("wall", Vector3f{ 0.0f, 0.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, false) };
		w.physics->Step(0.0f);
		ASSERT_EQ(w.physics->BindingCount(), 1u);
		TransformComponent* transform{ w.world.GetEntity(wall)->FindComponentByType<TransformComponent>() };

		// 位置だけ → Live(SetBodyTransform)。作り直さない。
		const uint64_t bindsBefore{ w.physics->BindCallCount() };
		transform->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore) << "Static の移動は Live";
		ExpectNear(w.BodyPosition(wall), Vector3f{ 3.0f, 0.0f, 0.0f }, 1e-5f);

		// 位置とスケールを同時に → Rebind(スケール = 形状の焼き込み)。姿勢は編集した位置。
		transform->SetLocalTransform(Vector3f{ -2.0f, 1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 2.0f, 2.0f, 2.0f });
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore + 1u) << "スケールの変更は作り直し";
		ExpectNear(w.BodyPosition(wall), Vector3f{ -2.0f, 1.0f, 0.0f }, 1e-5f); // Static は常に Transform から

		// スケール 2 の形状(半辺 1)で当たる: 上に落とした箱が y = 1 + 1 + 0.5 = 2.5 で止まる。
		const EntityHandle box{ w.SpawnBox("box", Vector3f{ -2.0f, 6.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		w.Run(300);
		EXPECT_NEAR(w.BodyPosition(box).GetY(), 2.5f, 0.05f);
	}

	/** Ready 前の Added / 変更は捨てる。Add → DestroyComponentImmediate は結線数を変えず、Add → DestroyComponent(遅延)は同期点で 1 回結線され flush で解除。 */
	TEST(PhysicsBindingContractTest, AddedBeforeReadyIsIgnoredAndDeferredDestroyBindsOnce)
	{
		BindingWorld w{};
		const EntityHandle id{ w.world.CreateEntity("building") };
		Entity* entity{ w.world.GetEntity(id) };
		auto* transform{ new TransformComponent{} };
		entity->AddComponent(transform);
		auto* collider{ new BoxColliderComponent{} };
		collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
		entity->AddComponent(collider);
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), 0u) << "Ready 前は結線を評価しない";
		EXPECT_EQ(w.physics->BindingCount(), 0u);
		w.world.NotifyEntityReady(id);
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), 1u) << "Ready で 1 回";
		EXPECT_EQ(w.physics->BindingCount(), 1u);

		// 同期点より前に Add → *Immediate 破棄: 部品は無いので結線数は変わらない。
		const EntityHandle other{ w.world.CreateEntity("other") };
		w.world.GetEntity(other)->AddComponent(new TransformComponent{});
		w.world.NotifyEntityReady(other);
		w.physics->Step(0.0f);
		ASSERT_EQ(w.physics->BindingCount(), 1u);
		auto* temporary{ new BoxColliderComponent{} };
		w.world.GetEntity(other)->AddComponent(temporary);
		w.world.GetEntity(other)->DestroyComponentImmediate(temporary->GetComponentHandle());
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindingCount(), 1u) << "部品が無いので結線されない";

		// Add → 遅延破棄: flush までは生きている = 同期点で 1 回結線され Step に参加、flush の Removing で解除される(D5)。
		auto* deferred{ new BoxColliderComponent{} };
		w.world.GetEntity(other)->AddComponent(deferred);
		w.world.GetEntity(other)->DestroyComponent(deferred->GetComponentHandle());
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindingCount(), 2u) << "遅延破棄の前の同期点では結線される";
		w.world.FlushPendingDestroys();
		EXPECT_EQ(w.physics->BindingCount(), 1u) << "Removing で即時解除";
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindingCount(), 1u);
	}

	/** Dynamic の箱の親のスケールを変える → 形状が作り直され(静止高さ)、位置の書き戻しだけでは作り直されない。 */
	TEST(PhysicsBindingContractTest, DynamicScaleChangeRebindsButWriteBackDoesNot)
	{
		BindingWorld w{};
		(void)w.SpawnFloor();
		const EntityHandle parent{ w.world.CreateEntity("parent") };
		auto* parentTransform{ new TransformComponent{} };
		w.world.GetEntity(parent)->AddComponent(parentTransform);
		w.world.NotifyEntityReady(parent);
		const EntityHandle box{ w.SpawnBox("box", Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true, parent) };
		w.physics->Step(0.0f);
		const uint64_t bindsAfterReady{ w.physics->BindCallCount() };
		w.Run(60); // 落下中 = 毎歩 Transform へ書き戻している
		EXPECT_EQ(w.physics->BindCallCount(), bindsAfterReady) << "自分の書き戻し(Transform の変更)では作り直さない";

		parentTransform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 2.0f, 2.0f, 2.0f });
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsAfterReady + 1u) << "親のスケール変更(Subtree 伝播)で作り直し";
		w.Run(400);
		EXPECT_NEAR(w.BodyPosition(box).GetY(), 1.0f, 0.05f) << "スケール 2 = 半辺 1 の静止高さ";
	}

	/** キャラクターの寸法変更は Rebind で、位置・速度(状態の保存 / 復元)を持ち越す。Interpolate は Live。 */
	TEST(PhysicsBindingContractTest, CharacterRebindCarriesStateAndInterpolateIsLive)
	{
		BindingWorld w{};
		(void)w.SpawnFloor();
		const EntityHandle player{ w.world.CreateEntity("player") };
		Entity* entity{ w.world.GetEntity(player) };
		auto* transform{ new TransformComponent{} };
		transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		entity->AddComponent(transform);
		auto* controller{ new CharacterControllerComponent{} };
		entity->AddComponent(controller);
		w.world.NotifyEntityReady(player);
		w.physics->Step(0.0f);
		ASSERT_EQ(w.physics->CharacterCount(), 1u);
		ASSERT_TRUE(w.physics->SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		w.Run(60); // 着地
		ASSERT_TRUE(w.physics->SetCharacterVelocity(player, Vector3f{ 2.0f, 0.0f, 0.0f }));
		w.Run(30); // 歩く
		WorldPhysicsAttachment::CharacterState before{};
		ASSERT_TRUE(w.physics->TryGetCharacterState(player, before));
		const uint64_t bindsBefore{ w.physics->BindCallCount() };

		controller->SetCapsule(0.4f, 0.7f); // 寸法 = Rebind
		w.physics->Step(0.0f);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore + 1u);
		WorldPhysicsAttachment::CharacterState after{};
		ASSERT_TRUE(w.physics->TryGetCharacterState(player, after));
		ExpectNear(after.position, before.position, 1e-4f); // 位置を持ち越す
		w.physics->Step(kH);
		ASSERT_TRUE(w.physics->TryGetCharacterState(player, after));
		EXPECT_NEAR(after.position.GetX() - before.position.GetX(), 2.0f * kH, 1e-2f) << "速度(入力)も持ち越し、次の歩で進む";

		controller->SetInterpolate(false);
		w.physics->Step(kShort);
		EXPECT_EQ(w.physics->BindCallCount(), bindsBefore + 1u) << "Interpolate は Live";
		ASSERT_TRUE(w.physics->TryGetCharacterState(player, after));
		EXPECT_NEAR(w.ShownPosition(player).GetX(), after.position.GetX(), 1e-4f) << "Off = 最新の歩をそのまま";
	}

	/** 資産待ち(Pending)を挟んだ作り直しでも、待ちが解けた結線へ物理の状態が持ち越される。 */
	TEST(PhysicsBindingContractTest, RebindSurvivesPendingShape)
	{
		BindingWorld w{};
		(void)w.SpawnFloor();
		const EntityHandle box{ w.SpawnBox("box", Vector3f{ 0.0f, 20.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true) };
		w.Run(30);
		w.physics->Step(kShort); // Transform が物理より後ろ
		const Vector3f physicsBefore{ w.BodyPosition(box) };
		ASSERT_GT(std::fabs(w.ShownPosition(box).GetY() - physicsBefore.GetY()), 1e-4f);

		// 未解決のメッシュ参照を持つ MeshCollider を足す → 結線は資産待ち(Pending。ボディは無い)。
		auto* meshCollider{ new MeshColliderComponent{} };
		meshCollider->ShapeSource() = TResourcePtr<ResStaticMesh>{ Guid::Generate() }; // id だけ(遅延解決。ロードは起きない)
		meshCollider->SetMode(MeshCollisionMode::Simple);
		w.world.GetEntity(box)->AddComponent(meshCollider);
		w.physics->Step(0.0f);
		Vector3f position{};
		Quaternion rotation{};
		EXPECT_FALSE(w.physics->TryGetBodyPose(box, position, rotation)) << "資産待ちの間はボディが無い";
		EXPECT_FALSE(w.physics->IsBound(box));
		w.physics->Step(0.0f);
		w.physics->Step(0.0f); // 待ちの間の再試行で状態を捨てない

		// 待ちを解く(形状源を外す = その部品は抜け、箱の部品で結線できる)→ 結線は保存した物理の姿勢から(Transform の補間値へ巻き戻らない)。
		meshCollider->ShapeSource() = TResourcePtr<ResStaticMesh>{};
		meshCollider->SetMode(MeshCollisionMode::None); // MarkChanged(値の変更として届く)
		w.physics->Step(0.0f);
		ASSERT_TRUE(w.physics->TryGetBodyPose(box, position, rotation));
		ExpectNear(position, physicsBefore, 1e-4f); // 待ちが解けた結線へ物理の姿勢が持ち越される
	}
}
