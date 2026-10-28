#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnCore/Math/Vector3.h>
#include <cstdint>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <memory>
#include <string_view>
#include "ScriptTestManagedDirectory.h"

// ライフサイクル(fixed/late/シミュレーションの始まり・終わり)・play mode・World API(スクリプトからの spawn)の検証。
// LifecycleProbeScript が発火回数を transform に焼く: position=(update,fixed,late) scale=(1+begin,1+end,1)。
namespace zen::test
{
	namespace
	{
		class ScriptLifecycleTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(zen::test::ScriptTestHostDesc()))
				{
					_host.reset();
					FAIL() << "ZenManaged.dll が見つかりません。";
				}
				_sink = _host->CreateSink();
			}

			void TearDown() override
			{
				_sink.reset();
				if (_host)
				{
					_host->Shutdown();
					_host.reset();
				}
			}

			[[nodiscard]] EntityHandle CreateTransformEntity(const char* name)
			{
				const EntityHandle id{ _world.CreateEntity(name) };
				_world.GetEntity(id)->AddComponent(new TransformComponent());
				return id;
			}

			void TickUpdate(float dt) { _scheduler.Tick(TickGroup::Update, TickInfo{ dt, ++_frame }); }
			void TickPreRender(float dt) { _scheduler.Tick(TickGroup::PreRender, TickInfo{ dt, _frame }); }

			[[nodiscard]] Vector3f Position(EntityHandle id)
			{
				return _world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation();
			}
			[[nodiscard]] Vector3f Scale(EntityHandle id)
			{
				return _world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalScale();
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};

		[[nodiscard]] EntityHandle FindByName(World& world, std::string_view name)
		{
			for (const EntityHandle root : world.Roots())
			{
				if (const Entity* entity{ world.GetEntity(root) }; entity != nullptr && entity->GetName() == name)
				{
					return root;
				}
			}
			return EntityHandle{};
		}
	}

	TEST_F(ScriptLifecycleTest, FixedLateAndPlayModeTransitions)
	{
		const EntityHandle id{ CreateTransformEntity("probe") };
		_sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.LifecycleProbeScript" }, {});

		// play(既定): dt=1/30 → fixed(1/60) が 2 回、update 1 回、PreRender で late 1 回。
		TickUpdate(1.0f / 30.0f);
		TickPreRender(1.0f / 30.0f);
		EXPECT_FLOAT_EQ(Position(id).GetX(), 1.0f); // update
		EXPECT_FLOAT_EQ(Position(id).GetY(), 2.0f); // fixed ×2
		EXPECT_FLOAT_EQ(Position(id).GetZ(), 1.0f); // late
		EXPECT_FLOAT_EQ(Scale(id).GetX(), 2.0f);    // OnBeginSimulation 1 回(attach 時=play 中・準備完了済み)

		// stop(edit): OnEndSimulation が発火し、以後 update/fixed/late は回らない。
		_host->SetPlayMode(false);
		EXPECT_FLOAT_EQ(Scale(id).GetY(), 2.0f);    // OnEndSimulation 1 回
		TickUpdate(1.0f / 30.0f);
		TickPreRender(1.0f / 30.0f);
		EXPECT_FLOAT_EQ(Position(id).GetX(), 1.0f); // 停止中は増えない

		// play 再開: OnBeginSimulation 2 回目、update 再開。
		_host->SetPlayMode(true);
		EXPECT_FLOAT_EQ(Scale(id).GetX(), 3.0f);    // OnBeginSimulation 2 回
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Position(id).GetX(), 2.0f);
	}

	TEST_F(ScriptLifecycleTest, OnSimulateRunsCancelsAndRestartsWithPlayMode)
	{
		const EntityHandle id{ CreateTransformEntity("simulate-probe") };
		_sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.SimulateProbeScript" }, {});
		// attach(play 中)で OnSimulate が同期区間(最初の await まで)を走らせる。
		EXPECT_FLOAT_EQ(Position(id).GetX(), 1.0f); // 起動 1 回
		EXPECT_FLOAT_EQ(Position(id).GetY(), 0.0f); // まだループ 0 周

		// NextFrame 再開でループが進む。
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Position(id).GetY(), 1.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Position(id).GetY(), 2.0f);

		// play 停止: 待機中の継続はキャンセルされ、以後は進まない(再開もされない)。
		_host->SetPlayMode(false);
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Position(id).GetY(), 2.0f);

		// play 再開: 新しい OnSimulate が起動し(2 回目)、ループが再び進む。
		_host->SetPlayMode(true);
		EXPECT_FLOAT_EQ(Position(id).GetX(), 2.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Position(id).GetY(), 3.0f);
	}

	// シミュレーションの順序の保証(GameplayScriptingModel.md §6): 同じ時機に始まる個体は全員の OnBeginSimulation の後に
	// 各自の OnSimulate が始まる / OnEndSimulation の前に OnSimulate が取り消される / 終わりは始まった個体だけ。
	// SimulationOrderProbeScript: position=(OnSimulate 開始時に始まっていた相手の数, 取り消しが先なら 1, End 回数) scale.X=1+Begin 回数。
	TEST_F(ScriptLifecycleTest, SimulationBeginsForAllBeforeAnySimulateAndCancelsBeforeEnd)
	{
		const EntityHandle a{ CreateTransformEntity("order-a") };
		const EntityHandle b{ CreateTransformEntity("order-b") };

		// ① 同じ attach バッチ(Prefab の生成と同じ経路): a の OnSimulate が始まる時点で b の OnBeginSimulation も済んでいる。
		_world.BeginAttachBatch();
		_sink->OnScriptAttached(a, StringView{ u8"ZenManaged.SelfTest.SimulationOrderProbeScript" }, {});
		_sink->OnScriptAttached(b, StringView{ u8"ZenManaged.SelfTest.SimulationOrderProbeScript" }, {});
		_world.EndAttachBatch();
		EXPECT_FLOAT_EQ(Position(a).GetX(), 2.0f) << "a の OnSimulate が b の OnBeginSimulation より先に始まった";
		EXPECT_FLOAT_EQ(Position(b).GetX(), 2.0f);
		EXPECT_FLOAT_EQ(Scale(a).GetX(), 2.0f); // Begin 1 回

		// ② play 停止: OnSimulate(待機中)を取り消し、その finally が終わってから OnEndSimulation。
		_host->SetPlayMode(false);
		EXPECT_FLOAT_EQ(Position(a).GetY(), 1.0f) << "OnEndSimulation の時点で OnSimulate が取り消されていない";
		EXPECT_FLOAT_EQ(Position(a).GetZ(), 1.0f); // End 1 回
		EXPECT_FLOAT_EQ(Position(b).GetZ(), 1.0f);

		// edit 中の取り外しには終わりが無い(始まっていない = 対が無い)。
		_sink->OnScriptDetached(b, StringView{ u8"ZenManaged.SelfTest.SimulationOrderProbeScript" });
		EXPECT_FLOAT_EQ(Position(b).GetZ(), 1.0f);

		// ③ play 開始: 全員の OnBeginSimulation → 各自の OnSimulate(ここでは a だけ)。
		_sink->OnScriptAttached(b, StringView{ u8"ZenManaged.SelfTest.SimulationOrderProbeScript" }, {}); // edit 中の attach = 始まらない
		_host->SetPlayMode(true);
		EXPECT_FLOAT_EQ(Position(a).GetX(), 2.0f) << "play 開始で a の OnSimulate が b の OnBeginSimulation より先に始まった";
		EXPECT_FLOAT_EQ(Scale(a).GetX(), 3.0f); // Begin 2 回

		// ④ play 中の取り外し: 取り消し → OnEndSimulation。
		_sink->OnScriptDetached(a, StringView{ u8"ZenManaged.SelfTest.SimulationOrderProbeScript" });
		EXPECT_FLOAT_EQ(Position(a).GetY(), 1.0f);
		EXPECT_FLOAT_EQ(Position(a).GetZ(), 2.0f); // End 2 回
	}

	TEST_F(ScriptLifecycleTest, ScriptCanSpawnEntitiesAndAttachScripts)
	{
		const EntityHandle id{ CreateTransformEntity("world-api-probe") };
		_sink->OnScriptAttached(id, StringView{ u8"ZenManaged.SelfTest.WorldApiProbeScript" }, {});

		TickUpdate(1.0f); // 初回 update で spawn+AddScript+Find の一巡
		EXPECT_FLOAT_EQ(Position(id).GetX(), 1.0f); // managed 側の検証(spawn/AddScript/Find)が成立

		const EntityHandle spawned{ FindByName(_world, "spawned-by-script") };
		ASSERT_FALSE(spawned == EntityHandle{}); // C++ 側からも存在が見える(TransformComponent 既定装備)
		ASSERT_NE(_world.GetEntity(spawned)->FindComponentByType<TransformComponent>(), nullptr);

		// 取り付けられた SelfTestScript が動く(次の update で +X)。
		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(Position(spawned).GetX(), 0.5f);

		// スクリプト経由の破棄も WorldObserver で追従する。
		_world.DestroyEntity(spawned);
		_world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		TickUpdate(0.5f); // クラッシュなし=detach 済み
	}
}
