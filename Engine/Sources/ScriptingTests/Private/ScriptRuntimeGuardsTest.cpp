#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstdint>
#include <cstdlib>
#include <memory>
#include <string>
#include <string_view>
#include "ScriptTestManagedDirectory.h"

#include <Windows.h>

// .NET ランタイムを組み込む側の守り(Docs/Design/ZnTask.md §5 の安全網と、ScriptHost の起動設定)を実 CoreCLR で確かめる:
//  - ランタイムの設定(地域に依存しないカルチャ・ワークステーションの GC・ゲーム中の低遅延の GC)
//  - 境界の外のスレッドで起きた C# の異常がエンジンのログへ届く(観測されない Task・捕まえていない例外)
//  - ZnTask ではない await の続きが、次の進めるフレームにシミュレーションのスレッドで走り、play の停止で捨てられる
//  - 診断の口を閉じる指定(Retail の既定)
namespace zen::test
{
	namespace
	{
		constexpr char8_t kSettingsProbe[]{ u8"ZenManaged.SelfTest.RuntimeSettingsProbeScript" };
		constexpr char8_t kUnobservedProbe[]{ u8"ZenManaged.SelfTest.UnobservedTaskProbeScript" };
		constexpr char8_t kUnhandledProbe[]{ u8"ZenManaged.SelfTest.UnhandledExceptionProbeScript" };
		constexpr char8_t kSyncContextProbe[]{ u8"ZenManaged.SelfTest.SyncContextProbeScript" };
		constexpr float kSustainedLowLatency{ 3.0f }; // System.Runtime.GCLatencyMode.SustainedLowLatency

		void CaptureLog(const char* data, const size_t length, void* context) noexcept
		{
			static_cast<std::string*>(context)->append(data, length);
		}

		/** このプロセスの .NET の診断の口(名前付きパイプ dotnet-diagnostic-<pid>。版によって後ろに -… が付きうる)があるか。 */
		[[nodiscard]] bool DiagnosticPipeExists()
		{
			const std::wstring name{ L"dotnet-diagnostic-" + std::to_wstring(::GetCurrentProcessId()) };
			const std::wstring prefix{ name + L"-" };
			WIN32_FIND_DATAW data{};
			const HANDLE find{ ::FindFirstFileW(L"\\\\.\\pipe\\*", &data) };
			if (find == INVALID_HANDLE_VALUE)
			{
				return false;
			}
			bool found{ false };
			do
			{
				const std::wstring_view entry{ data.cFileName };
				if (entry == name || entry.starts_with(prefix))
				{
					found = true;
					break;
				}
			} while (::FindNextFileW(find, &data) != FALSE);
			(void)::FindClose(find);
			return found;
		}

		class ScriptRuntimeGuardsTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				// death test の子はテストを最初から別プロセスで走らせる(親の CoreCLR を持ち込まない)。
				GTEST_FLAG_SET(death_test_style, "threadsafe");
			}

			void TearDown() override
			{
				Logger::SetExternalSink(nullptr);
				_sink.reset();
				if (_host)
				{
					_host->Shutdown();
					_host.reset();
				}
			}

			[[nodiscard]] bool StartHost(const ScriptHostDesc& desc)
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(desc))
				{
					_host.reset();
					return false;
				}
				_sink = _host->CreateSink();
				return true;
			}

			[[nodiscard]] EntityHandle Attach(const char8_t* scriptType)
			{
				const EntityHandle id{ _world.CreateEntity("runtime-guard-probe") };
				_world.GetEntity(id)->AddComponent(new TransformComponent());
				_sink->OnScriptAttached(id, StringView{ scriptType }, {});
				return id;
			}

			void TickUpdate()
			{
				_scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = ++_frame });
			}

			[[nodiscard]] Vector3f Translation(const EntityHandle id)
			{
				return _world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation();
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(ScriptRuntimeGuardsTest, RuntimeRunsWithGameSettings)
	{
		ASSERT_TRUE(StartHost(ScriptTestHostDesc())) << "ZenManaged が起動できません";
		const EntityHandle id{ Attach(kSettingsProbe) };
		TickUpdate();
		const Vector3f value{ Translation(id) };
		EXPECT_FLOAT_EQ(value.GetX(), 1.0f) << "カルチャが地域に依存しないモードではない";
		EXPECT_FLOAT_EQ(value.GetY(), 0.0f) << "サーバーの GC で動いている";
		EXPECT_FLOAT_EQ(value.GetZ(), kSustainedLowLatency) << "ゲーム中の GC が低遅延のモードではない";
	}

	TEST_F(ScriptRuntimeGuardsTest, UnobservedTaskExceptionReachesEngineLogOnce)
	{
		// 立て直したホストで登録が重なれば、同じ例外が 2 回報告される(Boot ごとの登録と Shutdown の外しの対応)。
		ASSERT_TRUE(StartHost(ScriptTestHostDesc()));
		_sink.reset();
		_host->Shutdown();
		_host.reset();
		ASSERT_TRUE(StartHost(ScriptTestHostDesc()));

		std::string log{};
		Logger::SetExternalSink(&CaptureLog, &log);
		const EntityHandle id{ Attach(kUnobservedProbe) };
		TickUpdate();
		EXPECT_FLOAT_EQ(Translation(id).GetX(), 1.0f) << "OnEnable の回数";
		Logger::Flush();
		Logger::SetExternalSink(nullptr);

		// 1 件の報告の中に印は 2 回出る(AggregateException の文言と内側の例外)。数えるのは報告の頭。
		const std::string report{ "[ManagedFault]" };
		const size_t first{ log.find(report) };
		ASSERT_NE(first, std::string::npos) << "観測されない Task の例外がログに届いていない:\n" << log;
		EXPECT_NE(log.find("unobserved-task-probe", first), std::string::npos) << log;
		EXPECT_EQ(log.find(report, first + report.size()), std::string::npos) << "同じ例外が 2 回以上報告された:\n" << log;
	}

	TEST_F(ScriptRuntimeGuardsTest, UnhandledExceptionOnManagedThreadIsLoggedBeforeExit)
	{
		EXPECT_EXIT(
			{
				if (StartHost(ScriptTestHostDesc()))
				{
					(void)Attach(kUnhandledProbe);
					TickUpdate();
				}
				std::exit(0); // ここまで来たら落ちなかった(期待と違う)
			},
			[](const int32_t exitCode) { return exitCode != 0; },
			"\\[ManagedFault\\].*unhandled-exception-probe"); // gtest の簡易正規表現('.' は改行に当たらない)
	}

	TEST_F(ScriptRuntimeGuardsTest, AwaitContinuationRunsOnSimulationThreadAtNextFrame)
	{
		ASSERT_TRUE(StartHost(ScriptTestHostDesc()));
		_host->SetPlayMode(true);
		const EntityHandle id{ Attach(kSyncContextProbe) };
		TickUpdate();
		EXPECT_FLOAT_EQ(Translation(id).GetY(), 1.0f) << "完了させたスレッドの上で続きがその場で走った";
		EXPECT_FLOAT_EQ(Translation(id).GetX(), 1.0f) << "続きがシミュレーションのスレッドで走っていない";
	}

	TEST_F(ScriptRuntimeGuardsTest, PlayStopDiscardsPendingContinuations)
	{
		ASSERT_TRUE(StartHost(ScriptTestHostDesc()));
		_host->SetPlayMode(true);
		const EntityHandle id{ Attach(kSyncContextProbe) };
		// attach の時点で OnEnable が続きを積んでいる。走る前に play を止めると捨てられ、再開しても走らない。
		_host->SetPlayMode(false);
		_host->SetPlayMode(true); // managed の play 状態はプロセス内で共有=後続テストへ edit mode を持ち越さない
		TickUpdate();
		TickUpdate();
		EXPECT_FLOAT_EQ(Translation(id).GetY(), 1.0f) << "OnEnable が走っていない";
		EXPECT_FLOAT_EQ(Translation(id).GetX(), 0.0f) << "play の停止で捨てたはずの続きが走った";
	}

	TEST_F(ScriptRuntimeGuardsTest, DisabledDiagnosticsLeavesNoDiagnosticPipe)
	{
		EXPECT_EXIT(
			{
				ScriptHostDesc desc{ ScriptTestHostDesc() };
				desc.enableManagedDiagnostics = false;
				const bool started{ StartHost(desc) };
				const bool pipe{ DiagnosticPipeExists() };
				std::exit(started && !pipe ? 0 : (started ? 2 : 3)); // 2 = 口が開いている / 3 = 起動できない
			},
			::testing::ExitedWithCode(0), "");
	}

	TEST_F(ScriptRuntimeGuardsTest, EnabledDiagnosticsOpensDiagnosticPipe)
	{
		// 閉じる側のテストが「何をしても口が無い」で通っていないことの対照。
		EXPECT_EXIT(
			{
				ScriptHostDesc desc{ ScriptTestHostDesc() };
				desc.enableManagedDiagnostics = true;
				const bool started{ StartHost(desc) };
				const bool pipe{ DiagnosticPipeExists() };
				std::exit(started && pipe ? 0 : (started ? 2 : 3)); // 2 = 口が無い / 3 = 起動できない
			},
			::testing::ExitedWithCode(0), "");
	}
}
