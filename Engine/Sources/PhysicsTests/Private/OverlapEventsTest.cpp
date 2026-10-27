#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <vector>

// 重なりのイベント(Docs/Design/OverlapEvents.md O1)のヘッドレス検証。受け手(NotifyOverlaps の Collider)の形を物理の確定姿勢で
// 問い合わせ、集合の差分で Begin / End を作る。配り手(C#)の代わりにテストが PendingOverlapEvents / TakeOverlapEvents を読む。
namespace zen
{
	namespace
	{
		constexpr float kDt{ 1.0f / 60.0f };
		using OverlapEvent = WorldPhysicsAttachment::OverlapEvent;
		using OverlapEndReason = WorldPhysicsAttachment::OverlapEndReason;

		struct OverlapWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };

			OverlapWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr); // tick 無し = Step() 手動駆動
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
			}
			~OverlapWorld()
			{
				world.Subsystems().Deinitialize();
			}

			[[nodiscard]] EntityHandle Spawn(const char* name, const Vector3f& position)
			{
				const EntityHandle id{ world.CreateEntity(name) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(position, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				world.GetEntity(id)->AddComponent(transform);
				return id;
			}

			void Ready(const EntityHandle id)
			{
				world.NotifyEntityReady(id);
				physics->SyncBindings(); // 結線は同期点で
			}

			/** 床(上面 y = 0。受け手ではない)。 */
			EntityHandle SpawnFloor()
			{
				const EntityHandle id{ Spawn("Floor", Vector3f{ 0.0f, -1.0f, 0.0f }) };
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(Vector3f{ 50.0f, 1.0f, 50.0f });
				world.GetEntity(id)->AddComponent(collider);
				Ready(id);
				return id;
			}

			/** 箱の Collider(受け手にするかどうか・クエリ専用かどうか・プロファイル)。 */
			BoxColliderComponent* AddBox(const EntityHandle id, const Vector3f& halfExtents, const bool queryOnly, const bool notify,
				const PhysicsCollisionProfile& profile = {})
			{
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(halfExtents);
				collider->SetQueryOnly(queryOnly);
				collider->SetNotifyOverlaps(notify);
				collider->SetObjectChannel(profile.objectChannel);
				collider->SetCollisionResponses(profile.responses);
				world.GetEntity(id)->AddComponent(collider);
				return collider;
			}

			/** 受け手の箱(クエリ専用 + 通知)。 */
			[[nodiscard]] EntityHandle SpawnReceiver(const char* name, const Vector3f& center, const Vector3f& halfExtents,
				const bool queryOnly = true)
			{
				const EntityHandle id{ Spawn(name, center) };
				(void)AddBox(id, halfExtents, queryOnly, true);
				Ready(id);
				return id;
			}

			/** Dynamic の球(半径 0.5)。 */
			[[nodiscard]] EntityHandle SpawnDynamicSphere(const char* name, const Vector3f& center, const PhysicsCollisionProfile& profile = {})
			{
				const EntityHandle id{ Spawn(name, center) };
				auto* collider{ new SphereColliderComponent{} };
				collider->SetRadius(0.5f);
				collider->SetObjectChannel(profile.objectChannel);
				collider->SetCollisionResponses(profile.responses);
				world.GetEntity(id)->AddComponent(collider);
				auto* rigidBody{ new RigidBodyComponent{} };
				rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
				world.GetEntity(id)->AddComponent(rigidBody);
				Ready(id);
				return id;
			}

			[[nodiscard]] EntityHandle SpawnCharacter(const char* name, const Vector3f& center)
			{
				const EntityHandle id{ Spawn(name, center) };
				world.GetEntity(id)->AddComponent(new CharacterControllerComponent{});
				Ready(id);
				return id;
			}

			void Steps(const int32_t count)
			{
				for (int32_t i{ 0 }; i < count; ++i)
				{
					physics->Step(kDt);
				}
			}

			[[nodiscard]] std::vector<OverlapEvent> Take()
			{
				std::vector<OverlapEvent> events(physics->PendingOverlapEvents().size());
				const uint32_t count{ physics->TakeOverlapEvents(events.data(), static_cast<uint32_t>(events.size())) };
				events.resize(count);
				return events;
			}

			[[nodiscard]] static uint64_t SerialOf(const EntityComponent* component)
			{
				return component != nullptr ? component->GetComponentHandle().serial : 0;
			}
			[[nodiscard]] uint64_t ColliderSerial(const EntityHandle id)
			{
				return SerialOf(world.GetEntity(id)->FindComponentByType<ColliderComponent>());
			}
		};

		[[nodiscard]] PhysicsCollisionProfile ProfileWith(const PhysicsCollisionResponse responseToChannel0)
		{
			PhysicsCollisionProfile profile{};
			profile.objectChannel = 1;
			profile.SetResponse(0, responseToChannel0);
			return profile;
		}
	}

	/** Dynamic の球が受け手の箱を落下で通る: 入った瞬間に Begin(Initial ではない)、出たら End(離れた)。相手は球の Collider。 */
	TEST(OverlapEventsTest, DynamicBodyEntersAndLeavesReceiver)
	{
		OverlapWorld scene{};
		(void)scene.SpawnFloor();
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) }; // y 2..4
		const EntityHandle sphere{ scene.SpawnDynamicSphere("Ball", Vector3f{ 0.0f, 8.0f, 0.0f }) };
		scene.Steps(1);
		EXPECT_TRUE(scene.physics->PendingOverlapEvents().empty()) << "まだ離れている";

		scene.Steps(180); // 3 秒: 箱を通って床(y 0.5)へ
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_FALSE(events[0].initial);
		EXPECT_FALSE(events[0].otherIsCharacter);
		EXPECT_EQ(events[0].receiver, receiver);
		EXPECT_EQ(events[0].receiverCollider, scene.ColliderSerial(receiver));
		EXPECT_EQ(events[0].other, sphere);
		EXPECT_EQ(events[0].otherComponent, scene.ColliderSerial(sphere));
		EXPECT_FALSE(events[1].begin);
		EXPECT_EQ(events[1].endReason, OverlapEndReason::Left);
		EXPECT_EQ(events[1].other, sphere);
		EXPECT_EQ(scene.physics->OverlapPairCount(), 0u);
	}

	/** 仮想キャラクターが受け手を歩いて通る: 相手 = CharacterControllerComponent(otherIsCharacter)。 */
	TEST(OverlapEventsTest, CharacterWalksThroughReceiver)
	{
		OverlapWorld scene{};
		(void)scene.SpawnFloor();
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 3.0f, 1.1f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f }) }; // 底 y 0.1 = 床(上面 0)には触れない
		const EntityHandle player{ scene.SpawnCharacter("Player", Vector3f{ 0.0f, 1.0f, 0.0f }) };
		ASSERT_TRUE(scene.physics->SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		scene.Steps(60); // 接地
		EXPECT_TRUE(scene.physics->PendingOverlapEvents().empty());
		ASSERT_TRUE(scene.physics->SetCharacterVelocity(player, Vector3f{ 2.0f, 0.0f, 0.0f }));
		scene.Steps(180); // 3 秒で x = 6 まで(箱 x 2.5..3.5 を通過)

		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_TRUE(events[0].otherIsCharacter);
		EXPECT_EQ(events[0].receiver, receiver);
		EXPECT_EQ(events[0].other, player);
		EXPECT_EQ(events[0].otherComponent,
			OverlapWorld::SerialOf(scene.world.GetEntity(player)->FindComponentByType<CharacterControllerComponent>()));
		EXPECT_FALSE(events[1].begin);
		EXPECT_EQ(events[1].endReason, OverlapEndReason::Left);
		EXPECT_TRUE(events[1].otherIsCharacter);
	}

	/** 最初から重なっている組は、両方がそろった最初のステップで Initial の Begin(ゴールなどは印で無視できる)。二重には出ない。 */
	TEST(OverlapEventsTest, InitialOverlapIsFlaggedOnce)
	{
		OverlapWorld scene{};
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle wall{ scene.Spawn("Wall", Vector3f{ 0.5f, 1.0f, 0.0f }) };
		(void)scene.AddBox(wall, Vector3f{ 0.5f, 0.5f, 0.5f }, false, false); // 押し返す Static の箱(受け手ではない)
		scene.Ready(wall);
		scene.Steps(3);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_TRUE(events[0].initial);
		EXPECT_EQ(events[0].receiver, receiver);
		EXPECT_EQ(events[0].other, wall);
		EXPECT_EQ(scene.physics->OverlapPairCount(), 1u);
	}

	/** 相手の Entity が消えたら End(消えた)。Collider だけ外れたら End(外れた)。どちらも Begin の無い End・End の無い Begin にならない。 */
	TEST(OverlapEventsTest, DestroyedAndDetachedEndReasons)
	{
		OverlapWorld scene{};
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 2.0f, 1.0f, 2.0f }) };
		const EntityHandle a{ scene.Spawn("A", Vector3f{ -1.0f, 1.0f, 0.0f }) };
		(void)scene.AddBox(a, Vector3f{ 0.4f, 0.4f, 0.4f }, false, false);
		scene.Ready(a);
		const EntityHandle b{ scene.Spawn("B", Vector3f{ 1.0f, 1.0f, 0.0f }) };
		(void)scene.AddBox(b, Vector3f{ 0.4f, 0.4f, 0.4f }, false, false);
		scene.Ready(b);
		scene.Steps(1);
		ASSERT_EQ(scene.Take().size(), 2u); // 2 つの Initial の Begin
		(void)receiver;

		scene.world.DestroyEntity(a);
		scene.world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		scene.world.GetEntity(b)->DestroyComponent(scene.world.GetEntity(b)->FindComponentByType<BoxColliderComponent>()->GetComponentHandle());
		scene.world.FlushPendingDestroys();
		scene.Steps(1); // SyncBindings(残った部品で結線し直し = B は当たる部品なし)→ 更新
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_FALSE(events[0].begin);
		EXPECT_EQ(events[0].other, a);
		EXPECT_EQ(events[0].endReason, OverlapEndReason::Destroyed);
		EXPECT_FALSE(events[1].begin);
		EXPECT_EQ(events[1].other, b);
		EXPECT_EQ(events[1].endReason, OverlapEndReason::Detached);
		EXPECT_EQ(scene.physics->OverlapPairCount(), 0u);
	}

	/** 通知を切る(NotifyOverlaps = false)は Live の変更: 次の更新で End(設定が変わった)。入れ直せば Initial の Begin。 */
	TEST(OverlapEventsTest, NotifyOffEndsWithSettingsChanged)
	{
		OverlapWorld scene{};
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle wall{ scene.Spawn("Wall", Vector3f{ 0.5f, 1.0f, 0.0f }) };
		(void)scene.AddBox(wall, Vector3f{ 0.5f, 0.5f, 0.5f }, false, false);
		scene.Ready(wall);
		scene.Steps(1);
		ASSERT_EQ(scene.Take().size(), 1u);

		const size_t bindings{ scene.physics->BindingCount() };
		scene.world.GetEntity(receiver)->FindComponentByType<BoxColliderComponent>()->SetNotifyOverlaps(false);
		scene.Steps(1);
		EXPECT_EQ(scene.physics->BindingCount(), bindings); // 作り直しではない(Live)
		std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_FALSE(events[0].begin);
		EXPECT_EQ(events[0].endReason, OverlapEndReason::SettingsChanged);

		scene.world.GetEntity(receiver)->FindComponentByType<BoxColliderComponent>()->SetNotifyOverlaps(true);
		scene.Steps(1);
		events = scene.Take();
		ASSERT_EQ(events.size(), 1u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_TRUE(events[0].initial) << "通知を入れた = 参加の始まり(重なったままなら Initial)";
		EXPECT_EQ(events[0].other, wall);
	}

	/**
	* 受け手同士の組は通知の設定に依らず 1 つ(鍵はハンドルの順)。片側の通知を切っても組は続き(イベント無し)、両方切ると End(設定が変わった)。
	* どちらを先に切っても同じ結果。
	*/
	TEST(OverlapEventsTest, ReceiverPairSurvivesOneSideTurningOff)
	{
		for (int32_t firstOff{ 0 }; firstOff < 2; ++firstOff)
		{
			OverlapWorld scene{};
			const EntityHandle a{ scene.SpawnReceiver("A", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
			const EntityHandle b{ scene.SpawnReceiver("B", Vector3f{ 0.5f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
			scene.Steps(1);
			ASSERT_EQ(scene.Take().size(), 1u) << firstOff;
			const EntityHandle first{ firstOff == 0 ? a : b };
			const EntityHandle second{ firstOff == 0 ? b : a };
			scene.world.GetEntity(first)->FindComponentByType<BoxColliderComponent>()->SetNotifyOverlaps(false);
			scene.Steps(1);
			EXPECT_TRUE(scene.Take().empty()) << "片側が受け手のまま = 同じ組が続く(" << firstOff << ")";
			EXPECT_EQ(scene.physics->OverlapPairCount(), 1u);
			scene.world.GetEntity(second)->FindComponentByType<BoxColliderComponent>()->SetNotifyOverlaps(false);
			scene.Steps(1);
			const std::vector<OverlapEvent> events{ scene.Take() };
			ASSERT_EQ(events.size(), 1u) << firstOff;
			EXPECT_FALSE(events[0].begin);
			EXPECT_EQ(events[0].endReason, OverlapEndReason::SettingsChanged);
		}
	}

	/**
	* 基準の問い合わせ(§1.5 e): 結線の時点で重なっていた相手が最初の固定ステップで出て行っても、Initial の Begin と End(離れた)が対で出る。
	* 逆に結線の時点で外にいた相手が最初のステップで入れば、Initial ではない Begin。
	*/
	TEST(OverlapEventsTest, BaselineQueryAtBindCatchesFirstStepLeavers)
	{
		OverlapWorld scene{};
		(void)scene.SpawnFloor();
		// 受け手は x 0..1(幅 1 m)。キャラクターは中心 x 0.5 で結線 = 重なっている。
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.5f, 1.1f, 0.0f }, Vector3f{ 0.5f, 1.0f, 0.5f }) };
		const EntityHandle player{ scene.SpawnCharacter("Player", Vector3f{ 0.5f, 0.9f, 0.0f }) };
		EXPECT_EQ(scene.physics->PendingOverlapEvents().size(), 1u) << "結線の同期点で基準の問い合わせ = Initial の Begin";
		ASSERT_TRUE(scene.physics->SetCharacterVelocity(player, Vector3f{ 120.0f, 0.0f, 0.0f })); // 1 歩で 2 m = 外へ
		scene.Steps(1);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_TRUE(events[0].initial);
		EXPECT_EQ(events[0].receiver, receiver);
		EXPECT_FALSE(events[1].begin);
		EXPECT_EQ(events[1].endReason, OverlapEndReason::Left);
	}

	/**
	* 関係の規則: Ignore は相手にならない。押し返す受け手(queryOnly = false)と Block の相手は物理の接触で重なりではない。
	* 押し返す受け手でも相手の応答が Overlap なら組になる。
	*/
	TEST(OverlapEventsTest, RelationDecidesWhoCanOverlap)
	{
		OverlapWorld scene{};
		(void)scene.SpawnFloor();
		// クエリ専用の受け手 + Ignore の相手 = 何も出ない。
		const EntityHandle receiver{ scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 1.1f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) }; // 床には触れない
		const EntityHandle ignored{ scene.Spawn("Ignored", Vector3f{ 0.5f, 1.0f, 0.0f }) };
		(void)scene.AddBox(ignored, Vector3f{ 0.3f, 0.3f, 0.3f }, false, false, ProfileWith(PhysicsCollisionResponse::Ignore));
		scene.Ready(ignored);
		scene.Steps(1);
		EXPECT_TRUE(scene.Take().empty());
		scene.world.DestroyEntity(ignored);
		scene.world.DestroyEntity(receiver);
		scene.world.FlushPendingDestroys();

		// 押し返す受け手(床の上の台)。Block の球は上に乗る = 接触(重なりではない)。Overlap の球は通り抜けて Begin / End。
		const EntityHandle solidReceiver{ scene.SpawnReceiver("Pad", Vector3f{ 10.0f, 1.0f, 0.0f }, Vector3f{ 2.0f, 0.5f, 2.0f }, false) }; // 浮いた台(床には触れない)
		const EntityHandle blocking{ scene.SpawnDynamicSphere("Blocking", Vector3f{ 10.0f, 3.0f, 0.0f }) };
		const EntityHandle passing{ scene.SpawnDynamicSphere("Passing", Vector3f{ 11.0f, 3.0f, 0.0f }, ProfileWith(PhysicsCollisionResponse::Overlap)) };
		scene.Steps(180);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_EQ(events[0].receiver, solidReceiver);
		EXPECT_EQ(events[0].other, passing);
		EXPECT_TRUE(events[0].begin);
		EXPECT_EQ(events[1].other, passing);
		EXPECT_EQ(events[1].endReason, OverlapEndReason::Left);
		(void)blocking;
	}

	/** 受け手同士は無向の組 1 つ(ハンドルの小さい方が receiver)。同じ Entity の Collider 同士は組にしない。 */
	TEST(OverlapEventsTest, ReceiversPairOnceAndNotWithinSameEntity)
	{
		OverlapWorld scene{};
		const EntityHandle first{ scene.SpawnReceiver("First", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle second{ scene.SpawnReceiver("Second", Vector3f{ 0.5f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		// 同じ Entity に受け手を 2 つ(互いに重なる)。
		const EntityHandle twin{ scene.Spawn("Twin", Vector3f{ 20.0f, 1.0f, 0.0f }) };
		(void)scene.AddBox(twin, Vector3f{ 1.0f, 1.0f, 1.0f }, true, true);
		(void)scene.AddBox(twin, Vector3f{ 0.5f, 0.5f, 0.5f }, true, true);
		scene.Ready(twin);
		scene.Steps(2);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_EQ(events[0].receiver, static_cast<uint64_t>(first) < static_cast<uint64_t>(second) ? first : second);
		EXPECT_EQ(scene.physics->OverlapPairCount(), 1u);
	}

	/** 2 回走らせて同じ列(受け手・相手の順が決まっている)。イベントは引き取るまで残り、Take は先頭から capacity 件。 */
	TEST(OverlapEventsTest, DeterministicOrderAndTakeSemantics)
	{
		const auto run{ [](std::vector<OverlapEvent>& out)
		{
			OverlapWorld scene{};
			(void)scene.SpawnFloor();
			(void)scene.SpawnReceiver("T1", Vector3f{ 0.0f, 3.0f, 0.0f }, Vector3f{ 3.0f, 1.0f, 3.0f });
			(void)scene.SpawnReceiver("T2", Vector3f{ 0.0f, 5.5f, 0.0f }, Vector3f{ 3.0f, 1.0f, 3.0f });
			for (int32_t i{ 0 }; i < 3; ++i)
			{
				(void)scene.SpawnDynamicSphere("Ball", Vector3f{ static_cast<float>(i) * 1.5f - 1.5f, 9.0f + static_cast<float>(i), 0.0f });
			}
			scene.Steps(240);
			out = scene.physics->PendingOverlapEvents();
			// Take: 先頭から 2 件だけ引き取る。
			OverlapEvent two[2]{};
			EXPECT_EQ(scene.physics->TakeOverlapEvents(two, 2), 2u);
			EXPECT_EQ(scene.physics->PendingOverlapEvents().size(), out.size() - 2);
			EXPECT_EQ(two[0].other, out[0].other);
			EXPECT_EQ(two[1].other, out[1].other);
		} };
		std::vector<OverlapEvent> a{};
		std::vector<OverlapEvent> b{};
		run(a);
		run(b);
		ASSERT_EQ(a.size(), 12u) << "球 3 個 × 受け手 2 つ × (Begin + End)";
		ASSERT_EQ(a.size(), b.size());
		for (size_t i{ 0 }; i < a.size(); ++i)
		{
			// serial はプロセス内の単調カウンタ(2 回目の World では値が違う)= Entity・向き・理由を比べる。
			EXPECT_EQ(a[i].receiver, b[i].receiver) << i;
			EXPECT_EQ(a[i].other, b[i].other) << i;
			EXPECT_EQ(a[i].begin, b[i].begin) << i;
			EXPECT_EQ(a[i].endReason, b[i].endReason) << i;
		}
	}

	/** 公開の順は(受け手, 相手)の昇順(§1-5)。内部の鍵は小さい方が a なので、受け手のハンドルが相手より大きい組で順が違い得る。 */
	TEST(OverlapEventsTest, EventsAreOrderedByReceiverThenOther)
	{
		OverlapWorld scene{};
		// 生成順 = ハンドルの順: 相手 A(最小)→ 受け手 R1 → 受け手 R2 → 相手 B(最大)。A は R2 と、B は R1 とだけ重なる。
		const EntityHandle otherA{ scene.Spawn("A", Vector3f{ 10.0f, 1.0f, 0.0f }) };
		(void)scene.AddBox(otherA, Vector3f{ 0.5f, 0.5f, 0.5f }, false, false);
		scene.Ready(otherA);
		const EntityHandle r1{ scene.SpawnReceiver("R1", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle r2{ scene.SpawnReceiver("R2", Vector3f{ 10.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f }) };
		const EntityHandle otherB{ scene.Spawn("B", Vector3f{ 0.0f, 1.0f, 0.0f }) };
		(void)scene.AddBox(otherB, Vector3f{ 0.5f, 0.5f, 0.5f }, false, false);
		scene.Ready(otherB);
		ASSERT_LT(otherA.raw, r1.raw);
		ASSERT_LT(r1.raw, r2.raw);
		ASSERT_LT(r2.raw, otherB.raw);
		scene.physics->BeginPlay();
		scene.Steps(1);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 2u);
		EXPECT_EQ(events[0].receiver, r1) << "鍵の順(A, R2)→(R1, B)ではなく受け手の順";
		EXPECT_EQ(events[0].other, otherB);
		EXPECT_EQ(events[1].receiver, r2);
		EXPECT_EQ(events[1].other, otherA);
		// CollectOverlaps(Initial の配り直し)も同じ順。
		std::vector<OverlapEvent> snapshot{};
		scene.physics->CollectOverlaps(snapshot);
		ASSERT_EQ(snapshot.size(), 2u);
		EXPECT_EQ(snapshot[0].receiver, r1);
		EXPECT_EQ(snapshot[1].receiver, r2);
	}

	/** play の停止で集合と保留を捨てる(End をまとめて出さない)。再開後の最初の更新は Initial。 */
	TEST(OverlapEventsTest, PlayStopDropsPairsWithoutEnd)
	{
		OverlapWorld scene{};
		(void)scene.SpawnReceiver("Trigger", Vector3f{ 0.0f, 1.0f, 0.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
		const EntityHandle wall{ scene.Spawn("Wall", Vector3f{ 0.5f, 1.0f, 0.0f }) };
		(void)scene.AddBox(wall, Vector3f{ 0.5f, 0.5f, 0.5f }, false, false);
		scene.Ready(wall);
		scene.physics->BeginPlay();
		scene.Steps(1);
		ASSERT_EQ(scene.physics->PendingOverlapEvents().size(), 1u);
		scene.physics->EndPlay();
		EXPECT_TRUE(scene.physics->PendingOverlapEvents().empty());
		EXPECT_EQ(scene.physics->OverlapPairCount(), 0u);
		scene.physics->BeginPlay();
		scene.Steps(1);
		const std::vector<OverlapEvent> events{ scene.Take() };
		ASSERT_EQ(events.size(), 1u);
		EXPECT_TRUE(events[0].begin);
		EXPECT_TRUE(events[0].initial);
	}
}
