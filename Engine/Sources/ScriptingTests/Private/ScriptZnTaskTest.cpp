#include <ZnEngine/Entity/EntityHandle.h>
#include <cstdint>
#include <ZnCore/Math/Quaternion.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnCore/Console/Console.h>

#include <memory>
#include "ScriptTestManagedDirectory.h"

// ZnTask(独自 awaitable)を実 CoreCLR 経由で検証する:
//  - NextFrame/Delay(ゲーム時間)/WaitUntil の再開タイミング(Update 先頭・ディスパッチ前の契約)
//  - detach による自動キャンセル(await 地点へ OCE 注入=finally が走る)
//  - play→edit 遷移の全キャンセル
// 進捗はスクリプトが transform.X へ、finally は Y=99 へ刻む(C++ 側から観測)。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kSequenceProbe[]{ u8"ZenManaged.SelfTest.ZnTaskProbeScript" };
		constexpr char8_t kLoopProbe[]{ u8"ZenManaged.SelfTest.ZnTaskLoopProbeScript" };

		class ScriptZnTaskTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(zen::test::ScriptTestHostDesc()))
				{
					_host.reset();
					FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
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

			[[nodiscard]] EntityHandle CreateProbeEntity(const char8_t* scriptType)
			{
				const EntityHandle id{ _world.CreateEntity("zntask-probe") };
				_world.GetEntity(id)->AddComponent(new TransformComponent());
				_sink->OnScriptAttached(id, StringView{ scriptType }, {});
				return id;
			}

			void TickUpdate(float deltaSeconds)
			{
				_scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = ++_frame });
			}

			[[nodiscard]] TransformComponent& Transform(EntityHandle id)
			{
				return *_world.GetEntity(id)->FindComponentByType<TransformComponent>();
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(ScriptZnTaskTest, PrimitivesResumeAtContractedTimes)
	{
		const EntityHandle id{ CreateProbeEntity(kSequenceProbe) };

		// tick1: NextFrame 再開 → X=1、Delay(0.09) 登録。
		TickUpdate(0.05f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 1.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 0.0f); // まだ完了していない

		// tick2: 経過 0.05 < 0.09 → まだ。
		TickUpdate(0.05f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 1.0f);

		// tick3: 経過 0.10 ≥ 0.09 → X=2、WaitUntil(X≥100) 登録。
		TickUpdate(0.05f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);

		// tick4: 述語は偽のまま。
		TickUpdate(0.05f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);

		// 外部(C++)が条件を満たす → 次 tick で述語が真=X=3、完了で finally が Y=99。
		{
			TransformComponent& transform{ Transform(id) };
			transform.SetLocalTransform(Vector3f{ 100.0f, 0.0f, 0.0f }, Quaternion::Identity, Vector3f{ 1.0f, 1.0f, 1.0f });
		}
		TickUpdate(0.05f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 3.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 99.0f);
	}

	TEST_F(ScriptZnTaskTest, DetachCancelsOwnedTasksAndRunsFinally)
	{
		const EntityHandle id{ CreateProbeEntity(kLoopProbe) };

		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 3.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 0.0f);

		// detach → 発行元紐付けの自動キャンセル(finally が Y=99 を刻む)。以後 X は増えない。
		_sink->OnScriptDetached(id, StringView{ kLoopProbe });
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 99.0f);
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 3.0f);
	}

	TEST_F(ScriptZnTaskTest, PhaseResumeMatchesTickContract)
	{
		const EntityHandle id{ CreateProbeEntity(u8"ZenManaged.SelfTest.ZnTaskPhaseProbeScript") };

		// dt=1/60 → 固定ステップ(1/60)が tick ごとに 1 回=X+1。PreRender は駆動していないので Z=0。
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetZ(), 0.0f);

		// dt=2/60 → 固定ステップ 2 回=X+2(重いフレームでは同一フレームに複数回来る契約)。
		TickUpdate(2.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 4.0f);

		// PreRender 位相(TickGroup::PreRender=LateUpdate)を駆動すると Z が進む。
		_scheduler.Tick(TickGroup::PreRender, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = _frame });
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetZ(), 1.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 4.0f); // fixed は動かない
	}

	TEST_F(ScriptZnTaskTest, SteadyStateLoopIsAllocationFree)
	{
		const EntityHandle id{ CreateProbeEntity(u8"ZenManaged.SelfTest.ZnTaskAllocProbeScript") };

		// ウォームアップ 10 + 計測 50 + 完了 1 フレーム回す。
		for (int i = 0; i < 62; ++i)
		{
			TickUpdate(1.0f / 60.0f);
		}
		// Y=1 なら計測 50 フレームのゲームスレッド確保が 0 バイト(X に確保バイト数が刻まれる)。
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 1.0f)
			<< "steady-state alloc = " << Transform(id).GetLocalTranslation().GetX() << " bytes";
	}

	TEST_F(ScriptZnTaskTest, ValueTaskAndWhenAllCompleteInOrder)
	{
		const EntityHandle id{ CreateProbeEntity(u8"ZenManaged.SelfTest.ZnTaskValueProbeScript") };

		// tick1: ComputeAsync(NextFrame→42)が解決 → X=42。WhenAll(0.02/0.05)登録。
		TickUpdate(0.03f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 42.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 0.0f);

		// tick2: 0.02 側だけ完了(WhenAll はまだ)。
		TickUpdate(0.03f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 0.0f);

		// tick3: 0.05 側も完了 → WhenAll 解決 → Y=42+8=50(FromResult のインライン値込み)。
		TickUpdate(0.03f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 50.0f);
	}

	TEST_F(ScriptZnTaskTest, StatsAndTasksConsoleCommandsAreSafe)
	{
		const EntityHandle id{ CreateProbeEntity(kLoopProbe) };
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);

		// 実機運用コマンドのスモーク(集計ログ+リセット / 未完了タスク一覧)。クラッシュしないこと。
		ConsoleRegistry::Get().Execute(u8"script.stats");
		ConsoleRegistry::Get().Execute(u8"script.tasks");
		ConsoleRegistry::Get().Execute(u8"script.stats"); // リセット後の再ダンプ

		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 3.0f); // 実行は無傷
	}

	TEST_F(ScriptZnTaskTest, PlayStopCancelsAllTasks)
	{
		const EntityHandle id{ CreateProbeEntity(kLoopProbe) };
		TickUpdate(1.0f / 60.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);

		// play→edit: 全 ZnTask キャンセル(finally=Y=99)。edit 中の tick では何も再開しない。
		_host->SetPlayMode(false);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetY(), 99.0f);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);

		// play 再開: OnBeginSimulation は再入ガード(_started)で再スポーンしない=X は動かないまま。
		_host->SetPlayMode(true);
		TickUpdate(1.0f / 60.0f);
		EXPECT_FLOAT_EQ(Transform(id).GetLocalTranslation().GetX(), 2.0f);
	}
}
