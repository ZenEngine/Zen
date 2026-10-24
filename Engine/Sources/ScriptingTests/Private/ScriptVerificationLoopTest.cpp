#include <ZnCore/Strings/String.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnInput/InputSystem.h>
#include <ZnInput/PlayerInput.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnScripting/ScriptHost.h>
#include <gtest/gtest.h>

#include <cstdint>
#include <memory>
#include <string>
#include <string_view>
#include "ScriptTestManagedDirectory.h"

// 検証ループ(Docs/Design/GameVerificationLoop.md): simulation tick・seed 付き乱数・状態のハッシュ・入力注入・playtest.run を
// C# ホストをヘッドレスで動かして確かめる。ZenManaged.dll が無い環境ではスキップ。
namespace zen
{
	namespace
	{
		constexpr const char8_t* kProbeType{ u8"ZenManaged.SelfTest.VerificationProbeScript" };

		/** C# のランタイム operation の応答を受ける器。 */
		struct Reply final
		{
			bool received{ false };
			bool ok{ false };
			std::string json{};
			std::string error{};
		};

		class LoopStage final
		{
		public:
			LoopStage()
				: host{ world, scheduler }
			{
			}

			[[nodiscard]] bool Initialize(const uint64_t seed)
			{
				world.Subsystems().Register<WorldGameClock>();
				world.Subsystems().Register<WorldGameSettings>();
				world.Subsystems().Register<WorldGameplayGate>();
				if (!host.Initialize(zen::test::ScriptTestHostDesc()))
				{
					return false;
				}
				host.SetResourceManager(resources);
				(void)registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
				registry.Get(0)->System().RegisterAction(input::InputActionDesc{ .name = u8"Probe", .valueType = input::InputActionValueType::Axis1D });
				if (!world.Subsystems().Initialize())
				{
					return false;
				}
				// 構成なし = 門は最初から開いている(GameFramework.md §2)。seed は起動構成から C# の ZnRandom へ。
				WorldGameSettings& settings{ *world.Subsystems().Get<WorldGameSettings>() };
				settings.launchChoice = ExperienceChoice::None;
				settings.seed = seed;
				host.SetActionSnapshotProvider(
					[](void* user, ScriptHost::ScriptActionState* out, const int32_t capacity) -> int32_t
					{
						auto* const self{ static_cast<LoopStage*>(user) };
						input::InputActionSnapshot buffer[16];
						const int32_t count{ self->registry.Get(0)->System().SnapshotActions(buffer, (std::min)(capacity, 16)) };
						for (int32_t i = 0; i < count; ++i)
						{
							out[i] = ScriptHost::ScriptActionState{
								.nameHash = buffer[i].nameHash, .x = buffer[i].value.x, .y = buffer[i].value.y, .z = buffer[i].value.z,
								.event = static_cast<uint8_t>(buffer[i].event), .active = buffer[i].active ? uint8_t{ 1 } : uint8_t{ 0 },
								.player = 0, .padding = 0 };
						}
						return count;
					}, this);
				host.SetInputInjectHandler(
					[](void* user, const int32_t playerIndex, const char* nameUtf8, const float x, const float y, const float z,
						const uint32_t delayTicks, const uint32_t holdTicks, const int32_t pressedEvent) -> int32_t
					{
						auto* const self{ static_cast<LoopStage*>(user) };
						input::PlayerInput* const player{ self->registry.Get(playerIndex) };
						return player != nullptr && player->System().Inject(StringView{ reinterpret_cast<const char8_t*>(nameUtf8) },
							input::InputActionValue{ x, y, z }, delayTicks, holdTicks, pressedEvent != 0) ? 1 : 0;
					}, this);
				host.SetRuntimeOperationReplyHandler(
					[](void* user, const uint64_t requestId, const int32_t ok, const char* resultJson, const char* error)
					{
						auto* const self{ static_cast<LoopStage*>(user) };
						Reply& reply{ self->replies[requestId] };
						reply.received = true;
						reply.ok = ok != 0;
						reply.json = resultJson != nullptr ? resultJson : "";
						reply.error = error != nullptr ? error : "";
					}, this);
				sink = host.CreateSink();
				probe = world.CreateEntity("probe");
				world.GetEntity(probe)->AddComponent(new TransformComponent{});
				sink->OnScriptAttached(probe, StringView{ kProbeType }, {});
				// managed の play 状態はプロセス内で共有で初期値は play。edit → play の遷移を明示して Play 開始の初期化
				// (ZnRandom.ResetRoots(seed) 等)を走らせる(ScriptGameSessionTest と同じ作法)。
				host.SetPlayMode(false);
				host.SetPlayMode(true);
				return true;
			}

			~LoopStage()
			{
				if (sink)
				{
					sink->OnScriptDetached(probe, StringView{ kProbeType });
					sink.reset();
				}
				host.Shutdown();
				world.Subsystems().Deinitialize();
			}

			LoopStage(const LoopStage&) = delete;
			LoopStage& operator=(const LoopStage&) = delete;

			/** 1 tick = 入力評価 → Update → EndSimulation(EngineLoop の順序と同じ)。 */
			void Tick()
			{
				WorldGameClock& clock{ *FindGameClock(world) };
				clock.BeginFrame(1.0f / 60.0f);
				if (clock.IsAdvancing())
				{
					registry.Get(0)->System().Tick(1.0f / 60.0f);
				}
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = ++frame });
				clock.EndSimulation();
				world.FlushPendingDestroys();
			}

			[[nodiscard]] Reply Call(const char8_t* name, const char8_t* params = u8"{}")
			{
				const uint64_t id{ ++nextRequest };
				const int32_t result{ host.InvokeRuntimeOperation(id, name, params) };
				EXPECT_EQ(result, 1) << "operation not accepted: " << reinterpret_cast<const char*>(name);
				return replies[id];
			}

			[[nodiscard]] float ProbeX()
			{
				return world.GetEntity(probe)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
			}

			[[nodiscard]] WorldGameClock& Clock() { return *FindGameClock(world); }

			World world{};
			TickScheduler scheduler{};
			ScriptHost host;
			ResourceManager resources{};
			input::PlayerInputRegistry registry{};
			std::unique_ptr<ScriptComponentSink> sink{};
			EntityHandle probe{};
			uint64_t frame{ 0 };
			uint64_t nextRequest{ 0 };
			std::unordered_map<uint64_t, Reply> replies{};
		};

		[[nodiscard]] std::string ExtractString(const std::string& json, const std::string_view key)
		{
			const std::string needle{ "\"" + std::string{ key } + "\":\"" };
			const size_t start{ json.find(needle) };
			if (start == std::string::npos)
			{
				return {};
			}
			const size_t begin{ start + needle.size() };
			return json.substr(begin, json.find('"', begin) - begin);
		}

		[[nodiscard]] bool Contains(const std::string& json, const std::string_view text)
		{
			return json.find(text) != std::string::npos;
		}
	}

	// 同じ seed・同じ tick 数なら 2 回の実行でハッシュが一致し、seed が違えば([SimState] の乱数が違うので)一致しない。
	TEST(ScriptVerificationLoopTest, SameSeedSameTicksGivesSameHash)
	{
		std::string first{};
		std::string second{};
		std::string other{};
		{
			LoopStage stage{};
			if (!stage.Initialize(42))
			{
				FAIL() << "ZenManaged.dll が見つからないか、初期化に失敗しました";
			}
			for (int i = 0; i < 30; ++i) { stage.Tick(); }
			EXPECT_EQ(stage.Clock().Tick(), 30u);
			const Reply reply{ stage.Call(u8"game.hash") };
			ASSERT_TRUE(reply.received);
			EXPECT_TRUE(reply.ok) << reply.error;
			first = ExtractString(reply.json, "hash");
			EXPECT_TRUE(Contains(reply.json, "\"tick\":30")) << reply.json;
		}
		{
			LoopStage stage{};
			ASSERT_TRUE(stage.Initialize(42));
			for (int i = 0; i < 30; ++i) { stage.Tick(); }
			second = ExtractString(stage.Call(u8"game.hash").json, "hash");
		}
		{
			LoopStage stage{};
			ASSERT_TRUE(stage.Initialize(43));
			for (int i = 0; i < 30; ++i) { stage.Tick(); }
			other = ExtractString(stage.Call(u8"game.hash").json, "hash");
		}
		EXPECT_FALSE(first.empty());
		EXPECT_EQ(first, second);
		EXPECT_NE(first, other);
	}

	// game.state は tick・安定キー・[SimState]/[Inspectable] の値を含み、[ZnProperty] は --include-design のときだけ。
	TEST(ScriptVerificationLoopTest, StateSnapshotHasTickKeysAndInspectableValues)
	{
		LoopStage stage{};
		if (!stage.Initialize(7))
		{
			FAIL() << "ZenManaged.dll が見つからないか、初期化に失敗しました";
		}
		for (int i = 0; i < 3; ++i) { stage.Tick(); }
		const Reply plain{ stage.Call(u8"game.state") };
		ASSERT_TRUE(plain.received && plain.ok) << plain.error;
		EXPECT_TRUE(Contains(plain.json, "\"tick\":3")) << plain.json;
		EXPECT_TRUE(Contains(plain.json, "\"seed\":7")) << plain.json;
		EXPECT_TRUE(Contains(plain.json, "\"key\":\"S:1\"")) << plain.json; // 実行時生成の通し番号(最初の Entity = 1)
		EXPECT_TRUE(Contains(plain.json, "\"Counter\":3")) << plain.json;
		EXPECT_TRUE(Contains(plain.json, "\"Phase\":\"odd\"")) << plain.json;
		EXPECT_FALSE(Contains(plain.json, "\"Speed\"")) << plain.json;
		const Reply design{ stage.Call(u8"game.state", u8"{\"includeDesign\":true}") };
		EXPECT_TRUE(Contains(design.json, "\"Speed\":1")) << design.json;
	}

	// input.inject: 次の tick から holdTicks の間だけアクションが効き、期限が過ぎると戻る。
	TEST(ScriptVerificationLoopTest, InjectedInputMovesProbeForHeldTicksOnly)
	{
		LoopStage stage{};
		if (!stage.Initialize(1))
		{
			FAIL() << "ZenManaged.dll が見つからないか、初期化に失敗しました";
		}
		stage.Tick();
		const Reply reply{ stage.Call(u8"input.inject", u8"{\"action\":\"Probe\",\"value\":1,\"holdTicks\":3}") };
		ASSERT_TRUE(reply.received && reply.ok) << reply.error;
		EXPECT_TRUE(Contains(reply.json, "\"appliedFrom\":2")) << reply.json;
		EXPECT_TRUE(Contains(reply.json, "\"appliedTo\":4")) << reply.json;
		for (int i = 0; i < 6; ++i) { stage.Tick(); }
		EXPECT_FLOAT_EQ(stage.ProbeX(), 3.0f); // Speed 1 × 3 tick
		const Reply unknown{ stage.Call(u8"input.inject", u8"{\"action\":\"Nope\",\"value\":1}") };
		EXPECT_TRUE(unknown.received);
		EXPECT_FALSE(unknown.ok);
	}

	// playtest.run: シナリオが tick を待ちながら進み、完了時に計測値付きの応答が(後のフレームで)届く。
	TEST(ScriptVerificationLoopTest, PlayTestRunsAcrossTicksAndReportsMeasures)
	{
		LoopStage stage{};
		if (!stage.Initialize(5))
		{
			FAIL() << "ZenManaged.dll が見つからないか、初期化に失敗しました";
		}
		stage.Tick();
		const Reply list{ stage.Call(u8"playtest.list") };
		ASSERT_TRUE(list.received && list.ok) << list.error;
		EXPECT_TRUE(Contains(list.json, "selftest.probe")) << list.json;

		const uint64_t id{ ++stage.nextRequest };
		ASSERT_EQ(stage.host.InvokeRuntimeOperation(id, u8"playtest.run", u8"{\"name\":\"selftest.probe\"}"), 1);
		EXPECT_FALSE(stage.replies[id].received) << "シナリオは tick を待つので即時には終わらない";
		for (int i = 0; i < 20 && !stage.replies[id].received; ++i) { stage.Tick(); }
		const Reply& done{ stage.replies[id] };
		ASSERT_TRUE(done.received) << "playtest.run が 20 tick で終わらない";
		EXPECT_TRUE(done.ok) << done.error << " " << done.json;
		EXPECT_TRUE(Contains(done.json, "\"name\":\"selftest.probe\"")) << done.json;
		EXPECT_TRUE(Contains(done.json, "\"deltaX\":{\"value\":5")) << done.json;

		const Reply missing{ stage.Call(u8"playtest.run", u8"{\"name\":\"nope\"}") };
		EXPECT_TRUE(missing.received);
		EXPECT_FALSE(missing.ok);
	}

	// 排他とキャンセル(§9.1): 実行中に 2 本目は即失敗、playtest.cancel で 1 本目が ok=false・cancelled=true で返る。
	TEST(ScriptVerificationLoopTest, PlayTestRejectsConcurrentRunAndCancels)
	{
		LoopStage stage{};
		if (!stage.Initialize(5))
		{
			FAIL() << "ZenManaged.dll が見つからないか、初期化に失敗しました";
		}
		stage.Tick();
		const uint64_t first{ ++stage.nextRequest };
		ASSERT_EQ(stage.host.InvokeRuntimeOperation(first, u8"playtest.run", u8"{\"name\":\"selftest.probe\"}"), 1);
		ASSERT_FALSE(stage.replies[first].received);

		const Reply second{ stage.Call(u8"playtest.run", u8"{\"name\":\"selftest.probe\"}") };
		EXPECT_TRUE(second.received);
		EXPECT_FALSE(second.ok);
		EXPECT_TRUE(Contains(second.error, "already running")) << second.error;
		EXPECT_FALSE(stage.replies[first].received) << "2 本目の拒否で 1 本目は終わらない";

		stage.Tick();
		const Reply cancel{ stage.Call(u8"playtest.cancel") };
		EXPECT_TRUE(cancel.received && cancel.ok) << cancel.error;
		EXPECT_TRUE(Contains(cancel.json, "\"cancelled\":true")) << cancel.json;
		const Reply& done{ stage.replies[first] };
		ASSERT_TRUE(done.received) << "キャンセルで完了通知が出る";
		EXPECT_FALSE(done.ok);
		EXPECT_TRUE(Contains(done.json, "\"cancelled\":true")) << done.json;

		// 取り消した後は次のシナリオを始められる。
		const Reply again{ stage.Call(u8"playtest.cancel") };
		EXPECT_TRUE(Contains(again.json, "\"cancelled\":false")) << again.json;
		const uint64_t third{ ++stage.nextRequest };
		ASSERT_EQ(stage.host.InvokeRuntimeOperation(third, u8"playtest.run", u8"{\"name\":\"selftest.probe\"}"), 1);
		for (int i = 0; i < 20 && !stage.replies[third].received; ++i) { stage.Tick(); }
		EXPECT_TRUE(stage.replies[third].received && stage.replies[third].ok) << stage.replies[third].error;
	}
}
