#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/RigidBodyComponent.h>
#include <ZnEngine/Components/CharacterControllerComponent.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>

#include <algorithm>
#include <cmath>
#include <cstdint>
#include <vector>

// 物理の表示補間(Docs/Design/PhysicsDisplayInterpolation.md §5.1)。物理の真実(TryGetCharacterState)は固定ステップの結果のまま、
// Transform には直前 2 歩の補間が毎フレーム書かれる(歩を進めないフレームも動く)ことを、Step() の手動駆動で確かめる。
namespace zen
{
	namespace
	{
		constexpr float kH{ 1.0f / 60.0f };     // 固定刻み
		constexpr float kSpeed{ 5.0f };         // 主人公の速さ(m/s。#99 の計測と同じ)
		constexpr float kShortDt{ 0.006f };     // 約 167 FPS のフレーム

		/** 床 + キャラクターを持つ World。Step() を手動で駆動する。 */
		struct InterpWorld final
		{
			World world{};
			WorldPhysicsAttachment* physics{ nullptr };
			EntityHandle player{};
			std::vector<Vector3f> stepStarts{}; // 各固定ステップの直前の位置(プレステップで記録 = prev の正本)
			struct ChangeProbe final : ChangeSink {}; // 変更の購読者(描画の binder の代わり。Transform の書き戻しが変更として積まれるかを見る)
			ChangeProbe changes{};

			InterpWorld()
			{
				world.Subsystems().Register<WorldPhysicsAttachment>(nullptr);
				(void)world.Subsystems().Initialize();
				physics = &world.Subsystems().GetRequired<WorldPhysicsAttachment>();
				world.SubscribeChanges(changes);
				SpawnFloor();
			}
			~InterpWorld()
			{
				world.Subsystems().Deinitialize();
				world.UnsubscribeChanges(changes);
			}

			void SpawnFloor()
			{
				const EntityHandle id{ world.CreateEntity("Floor") };
				Entity* entity{ world.GetEntity(id) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(Vector3f{ 0.0f, -1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				auto* collider{ new BoxColliderComponent{} };
				collider->SetHalfExtents(Vector3f{ 200.0f, 1.0f, 200.0f });
				entity->AddComponent(collider);
				world.NotifyEntityReady(id);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			}

			/** キャラクター(中心 y = 1 → 接地で 0.9)を置き、着地させ、+X へ一定速で歩かせる(1 秒予熱)。 */
			void SpawnWalkingPlayer(const EntityHandle parent = EntityHandle{}, const Vector3f& local = Vector3f{ 0.0f, 1.0f, 0.0f })
			{
				player = world.CreateEntity("Player");
				Entity* entity{ world.GetEntity(player) };
				auto* transform{ new TransformComponent{} };
				transform->SetLocalTransform(local, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
				entity->AddComponent(transform);
				entity->AddComponent(new CharacterControllerComponent{});
				if (!(parent == EntityHandle{}))
				{
					(void)world.SetParent(player, parent);
				}
				world.NotifyEntityReady(player);
				GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
				physics->SetPreStepCallback([this](float)
					{
						WorldPhysicsAttachment::CharacterState state{};
						if (physics->TryGetCharacterState(player, state))
						{
							stepStarts.push_back(state.position);
						}
					});
				ASSERT_TRUE(physics->SetCharacterVelocity(player, Vector3f{ 0.0f, -2.0f, 0.0f }));
				for (int32_t i{ 0 }; i < 60; ++i) { physics->Step(kH); } // 着地
				ASSERT_TRUE(physics->SetCharacterVelocity(player, Vector3f{ kSpeed, 0.0f, 0.0f }));
				for (int32_t i{ 0 }; i < 60; ++i) { physics->Step(kH); } // 予熱(最初の歩より前の区間を計測に入れない)
				// stepStarts.back() = 予熱の最後の歩の直前 = 補間の prev(消さない)
			}

			[[nodiscard]] Vector3f PhysicsPosition() const
			{
				WorldPhysicsAttachment::CharacterState state{};
				EXPECT_TRUE(physics->TryGetCharacterState(player, state));
				return state.position;
			}
			/** 画面に出る位置 = Transform(階層合成)。 */
			[[nodiscard]] Vector3f ShownPosition() { return ComputeWorldTransform(world, player).translation; }
			[[nodiscard]] float Alpha() const { return physics->Accumulator() / kH; }
			/** 前回の ClearChanged / WasChanged 以降に id が変更として積まれたか(引き取る = 消費する)。 */
			[[nodiscard]] bool WasChanged(const EntityHandle id)
			{
				std::vector<EntityChangeRecord> taken{};
				world.TakeChanges(changes, taken);
				return std::any_of(taken.begin(), taken.end(),
					[id](const EntityChangeRecord& record) { return record.entity == id; });
			}
			void ClearChanged()
			{
				std::vector<EntityChangeRecord> scratch{};
				world.TakeChanges(changes, scratch);
				world.AdvanceChangeTick();
			}
		};

		void ExpectNear(const Vector3f& actual, const Vector3f& expected, const float tol)
		{
			EXPECT_NEAR(actual.GetX(), expected.GetX(), tol);
			EXPECT_NEAR(actual.GetY(), expected.GetY(), tol);
			EXPECT_NEAR(actual.GetZ(), expected.GetZ(), tol);
		}
	}

	/** Transform = Lerp(直前の歩の前, 直前の歩の後, α)。0〜1 歩のフレームと 2〜3 歩のフレームの両方で式どおり(複数歩でも最後の 1 歩の前後)。 */
	TEST(DisplayInterpolationTest, TransformMatchesLerpOfLastStep)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		ASSERT_FALSE(w.stepStarts.empty());
		Vector3f prev{ w.stepStarts.back() }; // 予熱の最後の歩の直前
		Vector3f curr{ w.PhysicsPosition() };
		const float plan[]{ kShortDt, kShortDt, kShortDt, 2.5f * kH, 2.5f * kH, kShortDt, 0.4f * kH, 1.3f * kH, 2.5f * kH };
		bool sawZero{ false };
		bool sawMany{ false };
		for (const float dt : plan)
		{
			w.stepStarts.clear();
			w.physics->Step(dt);
			if (!w.stepStarts.empty())
			{
				prev = w.stepStarts.back(); // 複数歩なら最後の歩の直前
				curr = w.PhysicsPosition();
			}
			sawZero = sawZero || w.stepStarts.empty();
			sawMany = sawMany || w.stepStarts.size() >= 2;
			ExpectNear(w.ShownPosition(), Vector3f::Lerp(prev, curr, w.Alpha()), 1e-4f);
		}
		EXPECT_TRUE(sawZero) << "前提: 歩を進めないフレームを含む";
		EXPECT_TRUE(sawMany) << "前提: 1 フレームに複数歩進むフレームを含む";
	}

	/** 約 167 FPS: 止まって見えるフレームが無く、1 フレームの移動量 = 速さ × dt(歩をまたぐフレームも飛ばない)。物理の位置は歩のフレームだけ変わる。 */
	TEST(DisplayInterpolationTest, TransformAdvancesEveryFrame)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		Vector3f lastShown{ w.ShownPosition() };
		Vector3f lastPhysics{ w.PhysicsPosition() };
		int32_t physicsChanges{ 0 };
		int32_t steps{ 0 };
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			w.stepStarts.clear();
			w.physics->Step(kShortDt);
			steps += static_cast<int32_t>(w.stepStarts.size());
			const Vector3f shown{ w.ShownPosition() };
			const float dx{ shown.GetX() - lastShown.GetX() };
			EXPECT_NEAR(dx, kSpeed * kShortDt, 2e-3f) << "フレーム " << i << " の移動量が速さ × dt でない(階段)";
			EXPECT_GT(dx, 0.0f) << "フレーム " << i << " で止まって見える";
			lastShown = shown;
			const Vector3f physics{ w.PhysicsPosition() };
			if (physics.GetX() != lastPhysics.GetX())
			{
				++physicsChanges;
				lastPhysics = physics;
			}
		}
		EXPECT_EQ(physicsChanges, steps) << "物理の真実は歩のフレームだけ変わる";
		EXPECT_LT(steps, 120) << "前提: 描画が物理より速い(歩のないフレームがある)";
	}

	/** dt = h の駆動(game.step・固定 dt)では余りが 0 = Transform は 1 つ前の歩(余り 0 で最新を見せる特例は置かない)。 */
	TEST(DisplayInterpolationTest, FixedStepDrivingShowsPreviousPose)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		for (int32_t i{ 0 }; i < 10; ++i)
		{
			const Vector3f before{ w.PhysicsPosition() };
			w.physics->Step(kH);
			ASSERT_EQ(w.physics->Accumulator(), 0.0f);
			ExpectNear(w.ShownPosition(), before, 1e-5f); // 1 つ前の歩
			EXPECT_NEAR(w.PhysicsPosition().GetX() - before.GetX(), kSpeed * kH, 1e-3f);
		}
	}

	/** 書き戻しの回数を変えても(h/2 × 2 と h × 1)物理の真実はビット一致。分割の途中だけ Transform が中間値。 */
	TEST(DisplayInterpolationTest, InterpolatedWritesDoNotTouchPhysicsState)
	{
		InterpWorld a{};
		InterpWorld b{};
		a.SpawnWalkingPlayer();
		b.SpawnWalkingPlayer();
		ASSERT_EQ(a.PhysicsPosition().GetX(), b.PhysicsPosition().GetX()) << "前提: 同じ初期状態";

		a.physics->Step(0.5f * kH);
		EXPECT_EQ(a.PhysicsPosition().GetX(), b.PhysicsPosition().GetX()) << "半歩では物理が動かない";
		EXPECT_NEAR(a.Alpha(), 0.5f, 1e-5f);
		EXPECT_NEAR(a.PhysicsPosition().GetX() - a.ShownPosition().GetX(), 0.5f * kSpeed * kH, 1e-3f) << "途中は中間値";
		a.physics->Step(0.5f * kH);
		b.physics->Step(kH);
		EXPECT_EQ(a.PhysicsPosition().GetX(), b.PhysicsPosition().GetX()) << "終点の物理はビット一致";
		EXPECT_EQ(a.PhysicsPosition().GetY(), b.PhysicsPosition().GetY());
		EXPECT_NEAR(a.physics->Accumulator(), b.physics->Accumulator(), 1e-7f);
		ExpectNear(a.ShownPosition(), b.ShownPosition(), 1e-5f); // 終点では Transform も一致(どちらも余り ≈ 0)
	}

	/** 余り 0 の直後(固定 dt の予熱・ヒッチで余りを捨てた後)に短いフレームが来ても逆走しない。h/2 の連続でも毎フレーム前へ進む。 */
	TEST(DisplayInterpolationTest, NoBackwardMotionAfterZeroRemainder)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer(); // 予熱は Step(h) × 60 = 余り 0
		ASSERT_EQ(w.physics->Accumulator(), 0.0f);
		Vector3f last{ w.ShownPosition() };
		w.physics->Step(kShortDt);
		EXPECT_NEAR(w.ShownPosition().GetX() - last.GetX(), kSpeed * kShortDt, 2e-3f) << "予熱直後の短いフレームで逆走";

		// ヒッチ: maxStepsPerFrame(4)を超える dt → 余りを捨てて 0 に。次の短いフレームも前へ。
		w.physics->Step(10.0f * kH);
		ASSERT_EQ(w.physics->Accumulator(), 0.0f);
		last = w.ShownPosition();
		w.physics->Step(kShortDt);
		EXPECT_NEAR(w.ShownPosition().GetX() - last.GetX(), kSpeed * kShortDt, 2e-3f) << "ヒッチ直後の短いフレームで逆走";

		for (int32_t i{ 0 }; i < 20; ++i)
		{
			last = w.ShownPosition();
			w.physics->Step(0.5f * kH);
			EXPECT_NEAR(w.ShownPosition().GetX() - last.GetX(), kSpeed * 0.5f * kH, 2e-3f) << "h/2 の " << i << " 回目";
		}
	}

	/** デバッグ Pause(dt = 0)では Transform も変更マークも出ない。続く Step(h)(デバッグ Step)でちょうど 1 歩進む。 */
	TEST(DisplayInterpolationTest, PausedFramesKeepTransform)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		w.physics->Step(kShortDt); // 余り > 0 の状態にする
		ASSERT_GT(w.physics->Accumulator(), 0.0f);
		const Vector3f held{ w.ShownPosition() };
		w.ClearChanged();
		for (int32_t i{ 0 }; i < 10; ++i)
		{
			w.physics->Step(0.0f);
			ExpectNear(w.ShownPosition(), held, 0.0f);
			EXPECT_FALSE(w.WasChanged(w.player)) << "止まったフレーム " << i << " で変更マークが出た";
		}
		w.physics->Step(kH); // デバッグ Step 相当
		EXPECT_NEAR(w.ShownPosition().GetX() - held.GetX(), kSpeed * kH, 2e-3f) << "Step でちょうど 1 歩進む";
		EXPECT_TRUE(w.WasChanged(w.player));
	}

	/** 瞬間移動・復元は履歴を捨て、同じフレームの Transform が新しい位置(前の位置から滑らない)。 */
	TEST(DisplayInterpolationTest, TeleportSnapsTransformImmediately)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		const std::vector<uint8_t> saved{ w.physics->SaveCharacterState(w.player) };
		const Vector3f savedPosition{ w.PhysicsPosition() };
		w.physics->Step(kShortDt); // 物理の更新の後に Teleport
		w.ClearChanged();
		const Vector3f target{ 10.0f, 5.0f, -3.0f };
		ASSERT_TRUE(w.physics->TeleportCharacter(w.player, target));
		ExpectNear(w.ShownPosition(), target, 0.0f);
		EXPECT_TRUE(w.WasChanged(w.player));
		w.physics->Step(kShortDt); // 次のフレーム(歩なし)も前の位置から滑って来ない
		EXPECT_LT((w.ShownPosition() - target).Length(), 0.1f);

		for (int32_t i{ 0 }; i < 30; ++i) { w.physics->Step(kH); }
		ASSERT_TRUE(w.physics->RestoreCharacterState(w.player, Span<const uint8_t>{ saved.data(), saved.size() }));
		ExpectNear(w.ShownPosition(), savedPosition, 1e-5f);
	}

	/** 静止した剛体(スリープ)は Transform が変わらず変更マークも出ない(float の丸めによる 1e-7 m の揺れは書かない)。 */
	TEST(DisplayInterpolationTest, SleepingBodyIsQuiet)
	{
		InterpWorld w{};
		const EntityHandle box{ w.world.CreateEntity("DynamicBox") };
		{
			Entity* entity{ w.world.GetEntity(box) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 3.0f, 0.5f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
			entity->AddComponent(collider);
			auto* rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			entity->AddComponent(rigidBody);
			w.world.NotifyEntityReady(box);
			GetWorldPhysicsAttachment(w.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		for (int32_t i{ 0 }; i < 180; ++i) { w.physics->Step(kH); } // 落ちて止まる(3 秒)
		const Vector3f rest{ ComputeWorldTransform(w.world, box).translation };
		w.ClearChanged();
		for (int32_t i{ 0 }; i < 20; ++i)
		{
			w.physics->Step(kShortDt);
			ExpectNear(ComputeWorldTransform(w.world, box).translation, rest, 0.0f);
			EXPECT_FALSE(w.WasChanged(box)) << "静止中に変更マークが出た(" << i << ")";
		}
	}

	/** 補間 Off では Transform = 最新の歩(従来)。scale 2 の親の下でも親空間へ正しく逆合成される(ワールド位置 = 物理の位置・scale は 2 のまま)。 */
	TEST(DisplayInterpolationTest, InterpolationOffShowsPhysicsPoseAndKeepsHierarchyScale)
	{
		InterpWorld w{};
		const EntityHandle parent{ w.world.CreateEntity("ScaledParent") };
		{
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 2.0f, 2.0f, 2.0f });
			w.world.GetEntity(parent)->AddComponent(transform);
			w.world.NotifyEntityReady(parent);
			GetWorldPhysicsAttachment(w.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		w.SpawnWalkingPlayer(parent, Vector3f{ 0.0f, 0.5f, 0.0f }); // ワールド y = 1
		w.physics->SetDisplayInterpolation(false);
		for (int32_t i{ 0 }; i < 10; ++i)
		{
			w.physics->Step(kShortDt);
			const WorldTransform shown{ ComputeWorldTransform(w.world, w.player) };
			ExpectNear(shown.translation, w.PhysicsPosition(), 1e-4f);
			ExpectNear(shown.scale, Vector3f{ 2.0f, 2.0f, 2.0f }, 0.0f);
		}
		w.physics->SetDisplayInterpolation(true);
		w.physics->Step(kShortDt);
		EXPECT_LT(w.ShownPosition().GetX(), w.PhysicsPosition().GetX()) << "On に戻すと補間(最新の歩より後ろ)";
	}

	namespace
	{
		/** Dynamic の箱(任意で queryOnly の部品も)を置く。 */
		EntityHandle SpawnInterpBox(World& world, const Vector3f& position, const Quaternion& rotation, const bool withQueryPart,
			const bool interpolate = true)
		{
			const EntityHandle id{ world.CreateEntity("InterpBox") };
			Entity* entity{ world.GetEntity(id) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(position, rotation, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* collider{ new BoxColliderComponent{} };
			collider->SetHalfExtents(Vector3f{ 0.5f, 0.5f, 0.5f });
			entity->AddComponent(collider);
			if (withQueryPart)
			{
				auto* query{ new BoxColliderComponent{} };
				query->SetHalfExtents(Vector3f{ 1.0f, 1.0f, 1.0f });
				query->SetQueryOnly(true);
				entity->AddComponent(query);
			}
			auto* rigidBody{ new RigidBodyComponent{} };
			rigidBody->SetMotionType(PhysicsBodyMotion::Dynamic);
			rigidBody->SetInterpolate(interpolate);
			entity->AddComponent(rigidBody);
			world.NotifyEntityReady(id);
			GetWorldPhysicsAttachment(world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
			return id;
		}

		[[nodiscard]] bool SameRotation(const Quaternion& a, const Quaternion& b, const float tol)
		{
			return std::fabs(std::fabs(a.Dot(b)) - 1.0f) <= tol; // q と -q は同じ回転
		}
	}

	/** 動いて回る剛体(傾けて落とした箱)でも Transform = Lerp / Slerp(直前の歩の前後, α)。0〜1 歩と 2〜3 歩のフレームの両方。 */
	TEST(DisplayInterpolationTest, RigidBodyTransformMatchesLerpAndSlerp)
	{
		InterpWorld w{};
		const Quaternion tilt{ Quaternion::FromRotationZ(0.5f) };
		const EntityHandle box{ SpawnInterpBox(w.world, Vector3f{ 0.0f, 3.0f, 0.0f }, tilt, false) };
		std::vector<std::pair<Vector3f, Quaternion>> starts{}; // 各歩の直前の物理の姿勢
		w.physics->SetPreStepCallback([&](float)
			{
				Vector3f p{}; Quaternion r{};
				if (w.physics->TryGetBodyPose(box, p, r)) { starts.emplace_back(p, r); }
			});
		Vector3f prevP{}; Quaternion prevR{};
		ASSERT_TRUE(w.physics->TryGetBodyPose(box, prevP, prevR));
		Vector3f currP{ prevP }; Quaternion currR{ prevR };
		bool sawZero{ false }; bool sawMany{ false }; bool sawRotation{ false }; bool sawFall{ false };
		for (int32_t i{ 0 }; i < 240; ++i) // 約 2 秒: 落下 → 角で着地 → 倒れる → 静止
		{
			const float dt{ (i % 3 == 0) ? 2.5f * kH : 0.4f * kH };
			starts.clear();
			w.physics->Step(dt);
			if (!starts.empty())
			{
				prevP = starts.back().first; prevR = starts.back().second;
				ASSERT_TRUE(w.physics->TryGetBodyPose(box, currP, currR));
			}
			sawZero = sawZero || starts.empty();
			sawMany = sawMany || starts.size() >= 2;
			sawRotation = sawRotation || !SameRotation(currR, tilt, 1e-3f);
			sawFall = sawFall || currP.GetY() < 2.0f;
			const float alpha{ w.Alpha() };
			const WorldTransform shown{ ComputeWorldTransform(w.world, box) };
			ExpectNear(shown.translation, Vector3f::Lerp(prevP, currP, alpha), 1e-4f);
			EXPECT_TRUE(SameRotation(shown.rotation, Quaternion::Slerp(prevR, currR, alpha), 1e-5f)) << "フレーム " << i << " の回転が Slerp と違う";
		}
		EXPECT_TRUE(sawZero) << "前提: 歩を進めないフレームを含む";
		EXPECT_TRUE(sawMany) << "前提: 複数歩のフレームを含む";
		EXPECT_TRUE(sawFall) << "前提: 落ちた";
		EXPECT_TRUE(sawRotation) << "前提: 回転が変わる(傾けて落とした箱が倒れる)";
		w.physics->SetPreStepCallback({});
	}

	/**
	* 剛体ごと・キャラクターごとの Off(コンポーネントの Interpolate = false): 全体の補間は On のまま、その Entity だけ
	* Transform = 最新の歩の物理姿勢(α を使わない)。隣の On の剛体は補間されたまま。
	*/
	TEST(DisplayInterpolationTest, PerBodyInterpolateOffShowsLatestStep)
	{
		InterpWorld w{};
		const Quaternion tilt{ Quaternion::FromRotationZ(0.5f) };
		const EntityHandle raw{ SpawnInterpBox(w.world, Vector3f{ 0.0f, 3.0f, 0.0f }, tilt, false, false) };
		const EntityHandle smooth{ SpawnInterpBox(w.world, Vector3f{ 5.0f, 3.0f, 0.0f }, tilt, false, true) };
		bool sawDifference{ false };
		for (int32_t i{ 0 }; i < 90; ++i) // 落下中(毎フレーム動く)に 0.4 歩のフレームを重ねる
		{
			w.physics->Step(0.4f * kH);
			Vector3f rawP{}; Quaternion rawR{};
			ASSERT_TRUE(w.physics->TryGetBodyPose(raw, rawP, rawR));
			const WorldTransform rawShown{ ComputeWorldTransform(w.world, raw) };
			ExpectNear(rawShown.translation, rawP, 1e-5f);
			EXPECT_TRUE(SameRotation(rawShown.rotation, rawR, 1e-6f)) << "フレーム " << i << ": Off の剛体は最新の歩そのまま";

			Vector3f smoothP{}; Quaternion smoothR{};
			ASSERT_TRUE(w.physics->TryGetBodyPose(smooth, smoothP, smoothR));
			const float gap{ std::fabs(ComputeWorldTransform(w.world, smooth).translation.GetY() - smoothP.GetY()) };
			sawDifference = sawDifference || (w.Alpha() < 0.9f && gap > 1e-4f);
		}
		EXPECT_TRUE(sawDifference) << "前提: On の剛体は補間されて物理と違う位置に見える";
	}

	/** キャラクターごとの Off(CharacterControllerComponent::Interpolate = false): Transform = 最新の歩の位置。 */
	TEST(DisplayInterpolationTest, PerCharacterInterpolateOffShowsLatestStep)
	{
		InterpWorld w{};
		w.player = w.world.CreateEntity("RawPlayer");
		{
			Entity* entity{ w.world.GetEntity(w.player) };
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 1.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			entity->AddComponent(transform);
			auto* controller{ new CharacterControllerComponent{} };
			controller->SetInterpolate(false);
			entity->AddComponent(controller);
			w.world.NotifyEntityReady(w.player);
			w.physics->SyncBindings(); // 結線は同期点で
		}
		ASSERT_TRUE(w.physics->SetCharacterVelocity(w.player, Vector3f{ 0.0f, -2.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { w.physics->Step(kH); }
		ASSERT_TRUE(w.physics->SetCharacterVelocity(w.player, Vector3f{ kSpeed, 0.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 60; ++i) { w.physics->Step(kH); }
		for (int32_t i{ 0 }; i < 30; ++i)
		{
			w.physics->Step(kShortDt);
			ExpectNear(w.ShownPosition(), w.PhysicsPosition(), 1e-5f);
		}
	}

	/** Query(Sensor)ボディは歩ごとに solid の**物理の**姿勢へ追従する(Transform の補間値ではない)。 */
	TEST(DisplayInterpolationTest, QueryBodyFollowsSolidEachStep)
	{
		InterpWorld w{};
		const EntityHandle box{ SpawnInterpBox(w.world, Vector3f{ 0.0f, 3.0f, 0.0f }, Quaternion::FromRotationZ(0.5f), true) };
		Vector3f qp{}; Quaternion qr{};
		ASSERT_TRUE(w.physics->TryGetQueryBodyPose(box, qp, qr)) << "queryOnly の部品が Sensor ボディになっていない";
		int32_t movedSteps{ 0 };
		for (int32_t i{ 0 }; i < 120; ++i)
		{
			w.physics->Step(0.4f * kH); // 歩のあるフレームと無いフレームが混ざる
			Vector3f sp{}; Quaternion sr{};
			ASSERT_TRUE(w.physics->TryGetBodyPose(box, sp, sr));
			ASSERT_TRUE(w.physics->TryGetQueryBodyPose(box, qp, qr));
			ExpectNear(qp, sp, 1e-5f);
			EXPECT_TRUE(SameRotation(qr, sr, 1e-6f)) << "フレーム " << i;
			if (sp.GetY() < 2.9f) { ++movedSteps; }
		}
		EXPECT_GT(movedSteps, 0) << "前提: 落ちた";
	}

	/** 静止したキャラクターでも、親が動けばワールド姿勢を物理の位置へ書き直す(書いた値のキャッシュ比較だと取りこぼす)。 */
	TEST(DisplayInterpolationTest, ParentMoveRelocalizesStaticCharacter)
	{
		InterpWorld w{};
		const EntityHandle parent{ w.world.CreateEntity("Parent") };
		{
			auto* transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 0.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
			w.world.GetEntity(parent)->AddComponent(transform);
			w.world.NotifyEntityReady(parent);
			GetWorldPhysicsAttachment(w.world).SyncBindings(); // 結線は同期点で(Ready 直後に結線を期待する)
		}
		w.SpawnWalkingPlayer(parent, Vector3f{ 0.0f, 1.0f, 0.0f });
		ASSERT_TRUE(w.physics->SetCharacterVelocity(w.player, Vector3f{ 0.0f, 0.0f, 0.0f }));
		for (int32_t i{ 0 }; i < 30; ++i) { w.physics->Step(kH); } // 止まる
		const Vector3f physics{ w.PhysicsPosition() };
		ExpectNear(w.ShownPosition(), physics, 1e-4f);
		// 親だけを +X 10 m 動かす。物理は動かないので、子のローカルを書き直してワールドを物理の位置に保つ必要がある。
		w.world.GetEntity(parent)->FindComponentByType<TransformComponent>()->SetLocalTransform(
			Vector3f{ 10.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		w.physics->Step(kShortDt); // 歩なし
		ExpectNear(w.PhysicsPosition(), physics, 1e-5f);
		ExpectNear(w.ShownPosition(), physics, 1e-3f); // 親の移動に引きずられていない
	}

	/** 同じ World で Play をやり直す(BeginPlay)と履歴は今の物理の姿勢になり、最初の短いフレームで前回の歩へ戻らない。 */
	TEST(DisplayInterpolationTest, BeginPlayResetsHistoryToCurrentPose)
	{
		InterpWorld w{};
		w.SpawnWalkingPlayer();
		w.physics->Step(kShortDt); // 余り > 0 = Transform は最新の歩より後ろ
		ASSERT_LT(w.ShownPosition().GetX(), w.PhysicsPosition().GetX());
		w.physics->EndPlay();
		w.physics->BeginPlay();
		ExpectNear(w.ShownPosition(), w.PhysicsPosition(), 1e-5f);
		ASSERT_EQ(w.physics->Accumulator(), 0.0f);
		const Vector3f before{ w.ShownPosition() };
		w.physics->Step(kShortDt); // 歩なし。履歴が prev = curr なので Transform は動かない(戻りもしない)
		ExpectNear(w.ShownPosition(), before, 1e-6f);
	}
}
