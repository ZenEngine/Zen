#include <ZnPhysics/PhysicsTypes.h>
#include <ZnPhysics/PhysicsWorld.h>
#include <ZnPhysics/PhysicsQueryScene.h>
#include <ZnPhysics/PhysicsCharacter.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnPhysicsIntegration/WorldQueryAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnCore/Math/Quaternion.h>
#include <ZnCore/Math/Vector3.h>
#include <gtest/gtest.h>
#include <memory>

// 衝突チャネル(Docs/Design/CollisionChannels.md)のヘッドレス検証:
//  - 応答表の 2bit パック / 双方の弱い方で関係が決まる
//  - Jolt ボディ対: Block = 押し返す / Ignore = 抜ける / Overlap = 触れるが押し返さない(sensor 接触)
//  - レイ: ByChannel(相手の応答が Block)/ ByObjectType(種別マスク)
//  - ボディ無しクエリ(PhysicsQueryScene)も同じフィルタ
//  - キャラクター: Block の相手だけを床にする
//  - 結線層: コンポーネントのプリセット名を WorldGameSettings のプリセットで解く(未知の名前は生値へ退避)
namespace zen
{
	namespace
	{
		constexpr float kDt{ 1.0f / 60.0f };
		const Vector3f kDown{ 0.0f, -1.0f, 0.0f };

		[[nodiscard]] PhysicsCollisionProfile Profile(uint8_t channel, uint64_t responses = PhysicsCollisionProfile::kAllBlock)
		{
			PhysicsCollisionProfile profile{};
			profile.objectChannel = channel;
			profile.responses = responses;
			return profile;
		}

		/** 床(チャネル 0・全 Block。上面 y=0)+ 半辺 0.5 の動的箱(y=3・profile 指定)。 */
		struct ChannelScene final
		{
			PhysicsWorld world{};
			PhysicsBodyId floor{};
			PhysicsBodyId box{};

			explicit ChannelScene(const PhysicsCollisionProfile& boxProfile, const PhysicsCollisionProfile& floorProfile = Profile(0))
			{
				PhysicsBodyDesc floorDesc{};
				floorDesc.shape.type = PhysicsShapeType::Box;
				floorDesc.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
				floorDesc.motionType = PhysicsMotionType::Static;
				floorDesc.position = Vector3f{ 0.0f, -1.0f, 0.0f };
				floorDesc.profile = floorProfile;
				floor = world.CreateBody(floorDesc);

				PhysicsBodyDesc boxDesc{};
				boxDesc.shape.type = PhysicsShapeType::Box;
				boxDesc.shape.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
				boxDesc.motionType = PhysicsMotionType::Dynamic;
				boxDesc.position = Vector3f{ 0.0f, 3.0f, 0.0f };
				boxDesc.profile = boxProfile;
				box = world.CreateBody(boxDesc);
			}

			[[nodiscard]] float BoxY(int steps = 180)
			{
				for (int i = 0; i < steps; ++i)
				{
					world.Step(kDt);
				}
				Vector3f position{};
				Quaternion rotation{};
				EXPECT_TRUE(world.GetBodyTransform(box, position, rotation));
				return position.GetY();
			}
		};

		[[nodiscard]] float BoxRestY(const PhysicsCollisionProfile& boxProfile, const PhysicsCollisionProfile& floorProfile = Profile(0))
		{
			ChannelScene scene{ boxProfile, floorProfile };
			return scene.BoxY();
		}
	}

	TEST(CollisionChannelTest, ProfilePacksTwoBitsPerChannelAndCombinesWeakest)
	{
		PhysicsCollisionProfile a{};
		EXPECT_EQ(a.objectChannel, 0u);
		for (uint32_t c = 0; c < kPhysicsCollisionChannelCount; ++c)
		{
			EXPECT_EQ(a.GetResponse(c), PhysicsCollisionResponse::Block);
		}
		a.SetResponse(3, PhysicsCollisionResponse::Ignore);
		a.SetResponse(31, PhysicsCollisionResponse::Overlap);
		EXPECT_EQ(a.GetResponse(3), PhysicsCollisionResponse::Ignore);
		EXPECT_EQ(a.GetResponse(31), PhysicsCollisionResponse::Overlap);
		EXPECT_EQ(a.GetResponse(4), PhysicsCollisionResponse::Block); // 隣は無傷
		EXPECT_EQ(a.GetResponse(99), PhysicsCollisionResponse::Block); // 範囲外は Block
		a.SetResponse(3, PhysicsCollisionResponse::Block);
		EXPECT_EQ(a.responses & 0xFFull, 0xAAull);

		// 関係 = 弱い方。a(ch0) は ch5 を Block、b(ch5) は ch0 を Overlap → Overlap。b が Ignore なら Ignore。
		PhysicsCollisionProfile b{ Profile(5) };
		b.SetResponse(0, PhysicsCollisionResponse::Overlap);
		EXPECT_EQ(CombineCollisionResponses(a, b), PhysicsCollisionResponse::Overlap);
		b.SetResponse(0, PhysicsCollisionResponse::Ignore);
		EXPECT_EQ(CombineCollisionResponses(a, b), PhysicsCollisionResponse::Ignore);
		EXPECT_EQ(CombineCollisionResponses(b, a), PhysicsCollisionResponse::Ignore);
		b.SetResponse(0, PhysicsCollisionResponse::Block);
		EXPECT_EQ(CombineCollisionResponses(a, b), PhysicsCollisionResponse::Block);

		// クエリ受け入れ: ByChannel は相手の応答が Block のとき、ByObjectType は種別ビット。
		PhysicsQueryChannelFilter byChannel{};
		byChannel.traceChannel = 3;
		a.SetResponse(3, PhysicsCollisionResponse::Overlap);
		EXPECT_FALSE(PhysicsProfileAcceptsQuery(a, byChannel));
		a.SetResponse(3, PhysicsCollisionResponse::Block);
		EXPECT_TRUE(PhysicsProfileAcceptsQuery(a, byChannel));
		PhysicsQueryChannelFilter byType{};
		byType.objectTypeMask = 1u << 5;
		EXPECT_FALSE(PhysicsProfileAcceptsQuery(a, byType));
		EXPECT_TRUE(PhysicsProfileAcceptsQuery(b, byType));
		EXPECT_TRUE(PhysicsProfileAcceptsQuery(a, PhysicsQueryChannelFilter{})); // 既定 = 全部
	}

	TEST(CollisionChannelTest, BlockRestsIgnoreFallsThroughOverlapFallsThrough)
	{
		// Block(既定)= 床の上で静止。
		EXPECT_NEAR(BoxRestY(Profile(1)), 0.5f, 0.05f);
		// 箱が床のチャネル 0 を Ignore = 対を作らない → 床を抜けて落ち続ける。
		PhysicsCollisionProfile ignoreFloor{ Profile(1) };
		ignoreFloor.SetResponse(0, PhysicsCollisionResponse::Ignore);
		EXPECT_LT(BoxRestY(ignoreFloor), -5.0f);
		// 片方が Overlap = 触れるが押し返さない(sensor 接触)→ やはり抜ける。
		PhysicsCollisionProfile overlapFloor{ Profile(1) };
		overlapFloor.SetResponse(0, PhysicsCollisionResponse::Overlap);
		EXPECT_LT(BoxRestY(overlapFloor), -5.0f);
		// 床の側が箱のチャネル 1 を Ignore しても同じ(双方の弱い方)。
		PhysicsCollisionProfile floorIgnoresBox{ Profile(0) };
		floorIgnoresBox.SetResponse(1, PhysicsCollisionResponse::Ignore);
		EXPECT_LT(BoxRestY(Profile(1), floorIgnoresBox), -5.0f);
	}

	TEST(CollisionChannelTest, SetBodyCollisionProfileChangesPairing)
	{
		ChannelScene scene{ Profile(1) };
		EXPECT_NEAR(scene.BoxY(), 0.5f, 0.05f); // 静止
		PhysicsCollisionProfile read{};
		ASSERT_TRUE(scene.world.GetBodyCollisionProfile(scene.box, read));
		EXPECT_EQ(read, Profile(1));
		// 床を無視するプロファイルへ差し替え → 次のステップから抜ける。
		PhysicsCollisionProfile ignoreFloor{ Profile(1) };
		ignoreFloor.SetResponse(0, PhysicsCollisionResponse::Ignore);
		ASSERT_TRUE(scene.world.SetBodyCollisionProfile(scene.box, ignoreFloor));
		ASSERT_TRUE(scene.world.GetBodyCollisionProfile(scene.box, read));
		EXPECT_EQ(read, ignoreFloor);
		EXPECT_LT(scene.BoxY(), -1.0f);
		EXPECT_FALSE(scene.world.SetBodyCollisionProfile(PhysicsBodyId{}, ignoreFloor));
	}

	TEST(CollisionChannelTest, RayFiltersByTraceChannelAndObjectType)
	{
		// 床 = ch0(全 Block)。箱 = ch1、ch3(Visibility 相当)へは Ignore。箱は床のすぐ上(y=0.5 で静止済みの位置)。
		PhysicsWorld world{};
		PhysicsBodyDesc floorDesc{};
		floorDesc.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
		floorDesc.position = Vector3f{ 0.0f, -1.0f, 0.0f };
		const PhysicsBodyId floor{ world.CreateBody(floorDesc) };
		PhysicsBodyDesc boxDesc{};
		boxDesc.shape.halfExtents = Vector3f{ 0.5f, 0.5f, 0.5f };
		boxDesc.position = Vector3f{ 0.0f, 0.5f, 0.0f };
		boxDesc.profile = Profile(1);
		boxDesc.profile.SetResponse(3, PhysicsCollisionResponse::Ignore);
		const PhysicsBodyId box{ world.CreateBody(boxDesc) };
		ASSERT_TRUE(floor.IsValid() && box.IsValid());

		PhysicsRayHit hit{};
		// フィルタ無し = 一番手前(箱の上面 y=1)。
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, hit));
		EXPECT_EQ(hit.body, box);
		EXPECT_EQ(hit.objectChannel, 1u);
		EXPECT_NEAR(hit.position.GetY(), 1.0f, 0.01f);
		// ByChannel(3): 箱は ch3 を Ignore → 素通りして床。
		PhysicsQueryChannelFilter visibility{};
		visibility.traceChannel = 3;
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibility, hit));
		EXPECT_EQ(hit.body, floor);
		EXPECT_EQ(hit.objectChannel, 0u);
		EXPECT_NEAR(hit.position.GetY(), 0.0f, 0.01f);
		// ByChannel(7): 箱は Block → 箱。
		visibility.traceChannel = 7;
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, visibility, hit));
		EXPECT_EQ(hit.body, box);
		// ByObjectType(ch1 だけ)= 箱。(ch0 だけ)= 床。(ch2 だけ)= 何も無い。
		PhysicsQueryChannelFilter byType{};
		byType.objectTypeMask = 1u << 1;
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, byType, hit));
		EXPECT_EQ(hit.body, box);
		byType.objectTypeMask = 1u << 0;
		ASSERT_TRUE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, byType, hit));
		EXPECT_EQ(hit.body, floor);
		byType.objectTypeMask = 1u << 2;
		EXPECT_FALSE(world.CastRay(Vector3f{ 0.0f, 10.0f, 0.0f }, kDown, 100.0f, byType, hit));
	}

	TEST(CollisionChannelTest, QuerySceneFiltersByChannels)
	{
		PhysicsWorld store{};
		PhysicsQueryScene scene{ store };
		PhysicsShapeDesc slabDesc{};
		slabDesc.halfExtents = Vector3f{ 5.0f, 0.5f, 5.0f };
		const PhysicsShapeId slab{ store.CreateShape(slabDesc) };
		ASSERT_TRUE(slab.IsValid());
		// 上段(y=5・ch1・ch3 を Ignore)と下段(y=0・ch0・全 Block)。
		PhysicsCollisionProfile upperProfile{ Profile(1) };
		upperProfile.SetResponse(3, PhysicsCollisionResponse::Ignore);
		const PhysicsQueryInstanceId upper{ scene.Add(slab, Vector3f{ 0.0f, 5.0f, 0.0f }, Quaternion::Identity,
			Vector3f{ 1.0f, 1.0f, 1.0f }, 1u, 1u, upperProfile) };
		const PhysicsQueryInstanceId lower{ scene.Add(slab, Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity,
			Vector3f{ 1.0f, 1.0f, 1.0f }, 2u, 1u, Profile(0)) };
		ASSERT_TRUE(upper.IsValid() && lower.IsValid());

		PhysicsQueryHit hit{};
		PhysicsQueryFilter filter{};
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 20.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.instance, upper);
		EXPECT_EQ(hit.objectChannel, 1u);
		filter.channels.traceChannel = 3; // 上段は ch3 を Ignore → 下段
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 20.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.instance, lower);
		EXPECT_EQ(hit.objectChannel, 0u);
		filter.channels.traceChannel = -1;
		filter.channels.objectTypeMask = 1u << 0; // 種別 ch0 だけ
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 20.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.instance, lower);
		// 箱スイープも同じフィルタ。
		ASSERT_TRUE(scene.CastBox(Vector3f{ 0.2f, 0.2f, 0.2f }, Vector3f{ 0.0f, 20.0f, 0.0f }, Quaternion::Identity,
			kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.instance, lower);
		// プロファイルの差し替え(上段を ch0 に)→ 種別 ch0 のフィルタで上段が返る。
		ASSERT_TRUE(scene.SetProfile(upper, Profile(0)));
		ASSERT_TRUE(scene.CastRay(Vector3f{ 0.0f, 20.0f, 0.0f }, kDown, 100.0f, filter, hit));
		EXPECT_EQ(hit.instance, upper);
		EXPECT_FALSE(scene.SetProfile(PhysicsQueryInstanceId{}, Profile(0)));
	}

	TEST(CollisionChannelTest, CharacterOnlyStandsOnBlockingBodies)
	{
		const auto standY{ [](const PhysicsCollisionProfile& profile)
		{
			PhysicsWorld world{};
			PhysicsBodyDesc floor{};
			floor.shape.halfExtents = Vector3f{ 50.0f, 1.0f, 50.0f };
			floor.position = Vector3f{ 0.0f, -1.0f, 0.0f };
			(void)world.CreateBody(floor); // ch0・全 Block
			PhysicsCharacterDesc desc{};
			desc.position = Vector3f{ 0.0f, 2.0f, 0.0f };
			desc.profile = profile;
			PhysicsCharacter character{ world, desc };
			for (int i = 0; i < 120; ++i)
			{
				const bool grounded{ character.GetGroundState() == PhysicsGroundState::OnGround };
				const float vertical{ grounded ? 0.0f : character.GetLinearVelocity().GetY() + world.Gravity().GetY() * kDt };
				character.SetLinearVelocity(Vector3f{ 0.0f, vertical, 0.0f });
				world.Step(kDt);
				character.Update(kDt);
			}
			return character.GetPosition().GetY();
		} };
		EXPECT_NEAR(standY(Profile(2)), 0.9f, 0.05f); // Pawn(ch2)・全 Block = 立つ(カプセル中心 = 0.6 + 0.3)
		PhysicsCollisionProfile ghost{ Profile(2) };
		ghost.SetResponse(0, PhysicsCollisionResponse::Ignore);
		EXPECT_LT(standY(ghost), -5.0f); // 床を Ignore = 落ち続ける
		PhysicsCollisionProfile overlap{ Profile(2) };
		overlap.SetResponse(0, PhysicsCollisionResponse::Overlap);
		EXPECT_LT(standY(overlap), -5.0f); // Overlap も床にはならない
	}

	namespace
	{
		/** WorldPhysicsAttachment + WorldGameSettings(プリセット "Ghost" = ch5・ch0 を Ignore)。 */
		struct PresetWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };
			WorldQueryAttachment* query{ nullptr };
			PresetWorld()
			{
				world.Subsystems().Register<WorldGameSettings>();
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				world.Subsystems().Register<WorldQueryAttachment>(nullptr);
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
				query = &world.Subsystems().GetRequired<WorldQueryAttachment>();
				WorldGameSettings& settings{ world.Subsystems().GetRequired<WorldGameSettings>() };
				PhysicsCollisionProfile ghost{ Profile(5) };
				ghost.SetResponse(0, PhysicsCollisionResponse::Ignore);
				settings.collisionPresets.push_back(CollisionPresetDefinition{ String{ u8"Ghost" }, ghost.objectChannel, ghost.responses });
				settings.collisionPresets.push_back(CollisionPresetDefinition{ String{ u8"Solid" }, 1u, PhysicsCollisionProfile::kAllBlock });
			}
			~PresetWorld() { world.Subsystems().Deinitialize(); }

			EntityHandle Spawn(const Vector3f& position, const Vector3f& halfExtents, bool dynamic, StringView preset,
				uint8_t channel = 0, uint64_t responses = PhysicsCollisionProfile::kAllBlock)
			{
				const EntityHandle id{ world.CreateEntity("E") };
				Entity* entity{ world.GetEntity(id) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(halfExtents);
				collider->SetCollisionPreset(preset);
				collider->SetObjectChannel(channel);
				collider->SetCollisionResponses(responses);
				entity->AddComponent(collider);
				if (dynamic)
				{
					auto* rigidBody{ new RigidBodyComponent{} };
					rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
					entity->AddComponent(rigidBody);
				}
				world.NotifyEntityReady(id);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
				return id;
			}

			[[nodiscard]] float RestY(EntityHandle box, int steps = 240)
			{
				for (int i = 0; i < steps; ++i)
				{
					physics->Step(kDt);
				}
				return world.GetEntity(box)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetY();
			}
		};
	}

	TEST(CollisionChannelTest, BindingResolvesPresetNamesFromWorldGameSettings)
	{
		PresetWorld attached{};
		(void)attached.Spawn(Vector3f{ 0.0f, -1.0f, 0.0f }, Vector3f{ 50.0f, 1.0f, 50.0f }, false, u8""); // 床 = 生値(ch0 全 Block)
		// "Solid" = ch1 全 Block → 静止。"Ghost" = 床を Ignore → 抜ける。
		EXPECT_NEAR(attached.RestY(attached.Spawn(Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true, u8"Solid")), 0.5f, 0.05f);
		EXPECT_LT(attached.RestY(attached.Spawn(Vector3f{ 5.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true, u8"Ghost")), -5.0f);
		// 未知のプリセット名は生値へ退避: 生値が「床を Ignore」なら抜ける。
		PhysicsCollisionProfile rawGhost{ Profile(7) };
		rawGhost.SetResponse(0, PhysicsCollisionResponse::Ignore);
		EXPECT_LT(attached.RestY(attached.Spawn(Vector3f{ 10.0f, 3.0f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, true, u8"NoSuchPreset",
			rawGhost.objectChannel, rawGhost.responses)), -5.0f);
		// 結線されたボディのプロファイルは Physics 側からも読める。
		const EntityHandle solid{ attached.Spawn(Vector3f{ 20.0f, 0.5f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, false, u8"Solid") };
		PhysicsRayHit hit{};
		ASSERT_TRUE(attached.physics->Physics().CastRay(Vector3f{ 20.0f, 10.0f, 0.0f }, kDown, 100.0f, hit));
		EXPECT_EQ(hit.objectChannel, 1u);
		(void)solid;

		// ボディ無しクエリも同じ解決: "Ghost"(ch5)の箱を種別マスクで選べる。
		(void)attached.Spawn(Vector3f{ 30.0f, 0.5f, 0.0f }, Vector3f{ 0.5f, 0.5f, 0.5f }, false, u8"Ghost");
		PhysicsQueryFilter filter{};
		filter.channels.objectTypeMask = 1u << 5;
		PhysicsQueryHit queryHit{};
		ASSERT_TRUE(attached.query->CastRay(Vector3f{ 30.0f, 10.0f, 0.0f }, kDown, 100.0f, filter, queryHit));
		EXPECT_EQ(queryHit.objectChannel, 5u);
		EXPECT_NEAR(queryHit.position.GetY(), 1.0f, 0.01f);
		filter.channels.objectTypeMask = 1u << 1; // ch1 は x=30 に無い → 床(ch0)も対象外 → 当たらない
		EXPECT_FALSE(attached.query->CastRay(Vector3f{ 30.0f, 10.0f, 0.0f }, kDown, 100.0f, filter, queryHit));
	}
}
