#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResScriptData.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/PlayerStart.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnInput/InputArbiter.h>
#include <ZnInput/PlayerInputRegistry.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// ゲームフレームワーク v1 の起動の契約(GameFramework.md §2・§4〜§6・§9)を実 CoreCLR 経由で検証する:
//  - 準備(GameRules.OnPrepareAsync)が終わるまで通常のスクリプトの OnSimulate / Update が始まらない。準備完了の時点で参加者と初回の Body が揃う
//  - GameRules の決め方(Experience の指定 → プロジェクトの既定 → エンジン標準)と、解決できない型での起動の失敗
//  - 構成の決め方(層ごとの 継承 / 指定 / 構成なし)・ゲーム用シミュレーションの門(準備中・失敗中は閉じる)・必須の初回 Body
//  - ホットリロードの GameRules のフィールドの引き継ぎ(GameRulesCarryOver)
//  - ChoosePlayerStart の上書き・既定の選び方・自動リスポーン・World の切り替え(参加者は重複しない)
// C# 側は SelfTest/GameStartupProbeScript.cs。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.GameStartupProbeScript" };
		constexpr char8_t kCarryOverProbeType[]{ u8"ZenManaged.SelfTest.RulesCarryOverProbeScript" };

		// ExperienceDefinition.InitialBody の数値(InitialBodyPolicy)。
		constexpr int64_t kInitialBodyRequired{ 0 };
		constexpr int64_t kInitialBodyOptional{ 1 };
		constexpr Guid kBodyPrefabGuid{ 0xB0D2, 0x7 };
		constexpr Guid kExperienceGuid{ 0xE1, 0x7 };

		void AppendVarint(std::vector<uint8_t>& bytes, uint64_t value)
		{
			while (value >= 0x80)
			{
				bytes.push_back(static_cast<uint8_t>(value | 0x80));
				value >>= 7;
			}
			bytes.push_back(static_cast<uint8_t>(value));
		}

		/** ZTFS v2 の最小ライタ(StructValueTaggedCodec と同じビット規約)。 */
		struct ZtfsDocument final
		{
			std::vector<uint8_t> bytes{ 0x5A, 0x54, 0x46, 0x53, 0x02, 0x00 }; // 'ZTFS' + version 2

			void Field(const std::string& name, const uint8_t wire, const std::vector<uint8_t>& value)
			{
				AppendVarint(bytes, name.size());
				bytes.insert(bytes.end(), name.begin(), name.end());
				bytes.push_back(wire);
				AppendVarint(bytes, value.size());
				bytes.insert(bytes.end(), value.begin(), value.end());
			}

			void Int(const std::string& name, const int64_t value)
			{
				std::vector<uint8_t> encoded{};
				AppendVarint(encoded, (static_cast<uint64_t>(value) << 1) ^ static_cast<uint64_t>(value >> 63));
				Field(name, 2, encoded);
			}

			void Bool(const std::string& name, const bool value) { Field(name, 1, { static_cast<uint8_t>(value ? 1 : 0) }); }

			void Text(const std::string& name, const std::string& value)
			{
				Field(name, 6, std::vector<uint8_t>{ value.begin(), value.end() });
			}

			void Asset(const std::string& name, const Guid& id)
			{
				std::vector<uint8_t> encoded(16);
				std::memcpy(encoded.data(), &id.low, 8);
				std::memcpy(encoded.data() + 8, &id.high, 8);
				Field(name, 10, encoded);
			}

			[[nodiscard]] std::vector<std::byte> Bytes() const
			{
				std::vector<std::byte> result(bytes.size());
				std::memcpy(result.data(), bytes.data(), bytes.size());
				return result;
			}
		};

		[[nodiscard]] std::vector<std::byte> BuildBodyPrefab()
		{
			BinaryWriter writer{ 3 };
			uint32_t magic{ kCookedEntitiesMagic }; // 'ZPFB'
			uint32_t version{ kCookedEntitiesVersion }; // v5: 値は ZTFS v2(PrefabInstantiator.h)
			uint32_t dependencyCount{ 0 };
			uint32_t entityCount{ 1 };
			writer(magic, version, dependencyCount, entityCount);
			uint64_t localId{ 1 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{ u8"StartupBody" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 1 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String type{ u8"TransformComponent" };
			uint64_t componentLocalId{ 0 };
			writer(type, componentLocalId);
			TransformComponent transform{};
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
			const Span<const std::byte> data{ writer.GetData() };
			return std::vector<std::byte>{ data.begin(), data.end() };
		}

		[[nodiscard]] std::vector<EntityHandle> FindAllByName(World& world, const std::string_view name)
		{
			std::vector<EntityHandle> found{};
			for (Entity& entity : world.Entities())
			{
				if (entity.GetName() == name)
				{
					found.push_back(entity.GetId());
				}
			}
			return found;
		}

		[[nodiscard]] bool Has(World& world, const std::string_view name) { return !FindAllByName(world, name).empty(); }

		[[nodiscard]] float TranslationX(World& world, const EntityHandle id)
		{
			return world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
		}

		/** 共通の舞台: 入力 / カメラ / 起動構成の添付、Body の prefab、開始地点(番号 0 = X1 / 誰でも可 = X5)。 */
		class StartupStage final
		{
		public:
			StartupStage()
				: host{ world, scheduler }
			{
			}

			[[nodiscard]] bool Initialize(const bool withStarts = true, const bool withClock = false)
			{
				if (withClock)
				{
					// デバッグ用 Pause/Step のゲーム時計(Docs/Design/PlayPause.md)。Tick が BeginFrame / EndSimulation を回す。
					world.Subsystems().Register<WorldGameClock>();
				}
				if (!host.Initialize(zen::test::ScriptTestHostDesc()))
				{
					return false;
				}
				host.SetResourceManager(resources);
				(void)registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 });
				{
					ResPrefab prefab{};
					prefab.SetSourceGuid(kBodyPrefabGuid);
					const std::vector<std::byte> cooked{ BuildBodyPrefab() };
					prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
					(void)resources.AddProcedural<ResPrefab>(std::move(prefab));
				}
				world.Subsystems().Register<WorldInputAttachment>(&arbiter, &resources);
				world.Subsystems().Register<WorldCameraAttachment>();
				world.Subsystems().Register<WorldGameSettings>();
				world.Subsystems().Register<WorldGameplayGate>();
				if (!world.Subsystems().Initialize())
				{
					return false;
				}
				if (withStarts)
				{
					MakeStart("StartExact", 1.0f, 0);
					MakeStart("StartAny", 5.0f, kAnyPlayerStartIndex);
				}
				sink = host.CreateSink();
				return true;
			}

			~StartupStage()
			{
				if (sink)
				{
					sink->OnScriptDetached(probe, StringView{ probeType });
					sink.reset();
				}
				host.Shutdown(); // 操作権の解放(入力の結線)を添付が生きているうちに
				world.Subsystems().Deinitialize();
			}

			StartupStage(const StartupStage&) = delete;
			StartupStage& operator=(const StartupStage&) = delete;

			/** Experience(ExperienceDefinition の ScriptData)を登録する。initialBody < 0 = 書かない(既定 = 必須)。 */
			void AddExperience(const Guid& id, const std::string& rules, const bool autoRespawn,
				const bool withBody = true, const int64_t initialBody = -1)
			{
				ZtfsDocument values{};
				if (!rules.empty())
				{
					values.Text("Rules", rules);
				}
				if (withBody)
				{
					values.Asset("DefaultBody", kBodyPrefabGuid);
				}
				if (initialBody >= 0)
				{
					values.Int("InitialBody", initialBody);
				}
				values.Int("LocalParticipants", 1);
				values.Bool("AutoRespawn", autoRespawn);
				ResScriptData data{};
				data.SetSourceGuid(id);
				data.SetData(u8"ZenManaged.ExperienceDefinition", values.Bytes());
				(void)resources.AddProcedural<ResScriptData>(std::move(data));
			}

			[[nodiscard]] WorldGameSettings& Settings() { return *world.Subsystems().Get<WorldGameSettings>(); }

			void AttachProbe(const char8_t* type = kProbeType)
			{
				probe = world.CreateEntity("probe");
				probeType = type;
				world.GetEntity(probe)->AddComponent(new TransformComponent{});
				sink->OnScriptAttached(probe, StringView{ type }, {}); // play 中の attach → 起動が始まる
			}

			[[nodiscard]] bool GameplayOpen() const { return IsGameplayOpen(world); }

			/** 何フレームか進めても通常のスクリプトが始まらず、門も閉じたまま(起動失敗)であることを確かめる。 */
			void ExpectStartupFailed()
			{
				for (int i = 0; i < 10; ++i)
				{
					Tick();
				}
				EXPECT_FALSE(Has(world, "simulate-started"));
				EXPECT_FALSE(Has(world, "update-ran"));
				EXPECT_FALSE(GameplayOpen()) << "起動に失敗した World のゲーム用シミュレーションが進んでいる";
			}

			void Tick()
			{
				WorldGameClock* const clock{ FindGameClock(world) };
				if (clock != nullptr)
				{
					clock->BeginFrame(1.0f / 60.0f);
				}
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = ++frame });
				if (clock != nullptr)
				{
					clock->EndSimulation();
				}
				world.FlushPendingDestroys();
			}

			[[nodiscard]] WorldGameClock& Clock() { return *FindGameClock(world); }

			[[nodiscard]] bool TickUntil(const std::string_view name, const int maxFrames = 30)
			{
				for (int i = 0; i < maxFrames && !Has(world, name); ++i)
				{
					Tick();
				}
				return Has(world, name);
			}

			void Remove(const std::string_view name)
			{
				for (const EntityHandle id : FindAllByName(world, name))
				{
					world.DestroyEntity(id);
				}
				world.FlushPendingDestroys();
			}

			void ExpectNoFailures()
			{
				for (Entity& entity : world.Entities())
				{
					if (entity.GetName().starts_with("fail:"))
					{
						ADD_FAILURE() << "C# 側の期待外れ: " << entity.GetName();
					}
				}
			}

			World world{};
			TickScheduler scheduler{};
			ScriptHost host;
			ResourceManager resources{};
			input::PlayerInputRegistry registry{};
			input::InputArbiter arbiter{ registry };
			std::unique_ptr<ScriptComponentSink> sink{};
			EntityHandle probe{};
			const char8_t* probeType{ kProbeType };
			uint64_t frame{ 0 };

		private:
			void MakeStart(const char* name, const float x, const int32_t playerIndex)
			{
				const EntityHandle id{ world.CreateEntity(name) };
				auto* const transform{ new TransformComponent{} };
				transform->SetLocalTransform(Vector3f{ x, 0.0f, 0.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
				world.GetEntity(id)->AddComponent(transform);
				auto* const start{ new PlayerStartComponent{} };
				start->SetPlayerIndex(playerIndex);
				world.GetEntity(id)->AddComponent(start);
			}
		};
	}

	TEST(ScriptGameStartupTest, ScriptsWaitForPrepareAndWorldSwitchKeepsParticipants)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().projectDefaultRules = String{ u8"ZenManaged.SelfTest.ProbeRules" }; // Experience に指定なし → プロジェクトの既定

		(void)stage.world.CreateEntity("hold-startup"); // ProbeRules.OnPrepareAsync はこれが消えるまで待つ
		stage.AttachProbe();
		for (int i = 0; i < 5; ++i)
		{
			stage.Tick();
		}
		// 準備中: 通常のスクリプトは動かず、参加者の Body もまだ無い。ゲーム用シミュレーションの門も閉じている。
		EXPECT_FALSE(Has(stage.world, "simulate-started"));
		EXPECT_FALSE(Has(stage.world, "update-ran"));
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		EXPECT_FALSE(stage.GameplayOpen());

		stage.Remove("hold-startup");
		ASSERT_TRUE(stage.TickUntil("simulate-started"));
		ASSERT_TRUE(stage.TickUntil("update-ran"));
		EXPECT_TRUE(stage.GameplayOpen());
		EXPECT_TRUE(Has(stage.world, "body:yes"));
		EXPECT_TRUE(Has(stage.world, "rules:ProbeRules"));
		const std::vector<EntityHandle> bodies{ FindAllByName(stage.world, "StartupBody") };
		ASSERT_EQ(bodies.size(), 1u);
		EXPECT_FLOAT_EQ(TranslationX(stage.world, bodies[0]), 5.0f); // ProbeRules は誰でも可の地点を選ぶ

		// World の切り替え: 参加者は作り直さず、新しい World で初回スポーン(旧 Body は World の持ち物なので残る)。
		(void)stage.world.CreateEntity("switch-world");
		ASSERT_TRUE(stage.TickUntil("world-switched"));
		EXPECT_EQ(FindAllByName(stage.world, "StartupBody").size(), 2u);
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, UnresolvedRulesTypeFailsStartupAndScriptsNeverRun)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		constexpr Guid kBroken{ 0xE2, 0x7 };
		stage.AddExperience(kExperienceGuid, "", false);
		stage.AddExperience(kBroken, "Game.NoSuchRules", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().levelChoice = ExperienceChoice::Use; // レベル > プロジェクト
		stage.Settings().levelExperience = kBroken;

		stage.AttachProbe();
		stage.ExpectStartupFailed();
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, EngineDefaultRulesChooseExactStartAndAutoRespawn)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		constexpr Guid kRespawning{ 0xE3, 0x7 };
		stage.AddExperience(kRespawning, "", true);
		stage.Settings().launchChoice = ExperienceChoice::Use; // 起動時の指定(ルールの指定なし・プロジェクトの既定なし → エンジン標準)
		stage.Settings().launchExperience = kRespawning;

		stage.AttachProbe();
		ASSERT_TRUE(stage.TickUntil("simulate-started"));
		EXPECT_TRUE(Has(stage.world, "rules:GameRules"));
		std::vector<EntityHandle> bodies{ FindAllByName(stage.world, "StartupBody") };
		ASSERT_EQ(bodies.size(), 1u);
		EXPECT_FLOAT_EQ(TranslationX(stage.world, bodies[0]), 1.0f); // 既定: 番号の一致する地点が先
		const EntityHandle first{ bodies[0] };

		stage.world.DestroyEntity(first);
		stage.world.FlushPendingDestroys();
		for (int i = 0; i < 5; ++i)
		{
			stage.Tick();
		}
		bodies = FindAllByName(stage.world, "StartupBody");
		ASSERT_EQ(bodies.size(), 1u); // 消失の検出 → OnBodyLost → 自動リスポーン
		EXPECT_NE(bodies[0], first);
		EXPECT_FLOAT_EQ(TranslationX(stage.world, bodies[0]), 1.0f);
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, ExplicitNoneOverridesProjectDefault)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().levelChoice = ExperienceChoice::None; // プロジェクト既定があっても構成なし(描画・物理だけのテストレベル)

		stage.AttachProbe();
		ASSERT_TRUE(stage.TickUntil("no-config"));
		EXPECT_TRUE(Has(stage.world, "rules:none"));
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		EXPECT_TRUE(stage.GameplayOpen());
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, InheritFallsThroughToProjectDefault)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		constexpr Guid kIgnored{ 0xE4, 0x7 };
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().levelChoice = ExperienceChoice::Inherit;
		stage.Settings().levelExperience = kIgnored; // 継承の層の id は見ない

		stage.AttachProbe();
		ASSERT_TRUE(stage.TickUntil("simulate-started"));
		EXPECT_TRUE(Has(stage.world, "rules:GameRules"));
		EXPECT_TRUE(Has(stage.world, "body:yes"));
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, SpecifiedButEmptyExperienceFailsStartup)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().launchChoice = ExperienceChoice::Use; // 「指定」なのに資産が空 → 下の層へ黙って落ちない
		stage.Settings().launchExperience = Guid{};

		stage.AttachProbe();
		stage.ExpectStartupFailed();
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, RequiredInitialBodyThatCannotSpawnFailsStartup)
	{
		StartupStage stage{};
		if (!stage.Initialize(/*withStarts*/ false))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false); // InitialBody の既定 = 必須
		stage.Settings().projectExperience = kExperienceGuid;

		stage.AttachProbe();
		stage.ExpectStartupFailed(); // 開始地点が無い → 初回スポーン失敗 → 起動失敗
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, RequiredInitialBodyWithoutDefaultBodyFailsStartup)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false, /*withBody*/ false, kInitialBodyRequired);
		stage.Settings().projectExperience = kExperienceGuid;

		stage.AttachProbe();
		stage.ExpectStartupFailed();
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, OptionalInitialBodyStartsWithoutBodyWhenSpawnFails)
	{
		StartupStage stage{};
		if (!stage.Initialize(/*withStarts*/ false))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false, /*withBody*/ true, kInitialBodyOptional);
		stage.Settings().projectExperience = kExperienceGuid;

		stage.AttachProbe();
		ASSERT_TRUE(stage.TickUntil("simulate-started")); // 失敗はエラーログだけで Body なしのまま始める
		EXPECT_TRUE(Has(stage.world, "body:no"));
		EXPECT_TRUE(stage.GameplayOpen());
		stage.ExpectNoFailures();
	}

	// デバッグ用 Pause の予約(Docs/Design/PlayPause.md §5): 準備中に出した Pause は準備完了の瞬間に効く。
	// そのフレームでは OnSimulate の開始・Update が走らず、Step した最初のフレームで本来の順序どおりに走る。
	TEST(ScriptGameStartupTest, ReservedPauseStopsAtReadyAndStepResumes)
	{
		StartupStage stage{};
		if (!stage.Initialize(/*withStarts*/ true, /*withClock*/ true))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().projectDefaultRules = String{ u8"ZenManaged.SelfTest.ProbeRules" };

		(void)stage.world.CreateEntity("hold-startup");
		stage.AttachProbe();
		stage.Tick();
		stage.Clock().SetPauseRequested(true);
		EXPECT_TRUE(stage.Clock().IsPauseReserved()); // 準備中 = 予約(止めない)

		stage.Remove("hold-startup");
		for (int i = 0; i < 20; ++i)
		{
			stage.Tick();
		}
		EXPECT_TRUE(stage.GameplayOpen());               // 準備は完了した
		EXPECT_TRUE(stage.Clock().IsPauseEffective());   // その瞬間に止まった
		EXPECT_FALSE(Has(stage.world, "simulate-started")) << "準備完了の瞬間に OnSimulate が始まった";
		EXPECT_FALSE(Has(stage.world, "update-ran")) << "止まったフレームで Update が走った";

		stage.Clock().RequestSteps(1);
		stage.Tick();
		EXPECT_TRUE(Has(stage.world, "simulate-started")); // 保留した OnSimulate が Step のフレームで始まる
		EXPECT_TRUE(Has(stage.world, "update-ran"));       // 同じフレームの Update も走る
		EXPECT_TRUE(Has(stage.world, "body:yes"));
		stage.ExpectNoFailures();
	}

	// Pause 中は ZnTask の継続(WaitUntil の条件を含む)を再開しない。World の切り替え中に出した Pause は予約になり、
	// 切り替えが終わった瞬間に効く(待っていた呼び出し元の続きは Step まで保留)。
	TEST(ScriptGameStartupTest, PauseHoldsContinuationsAndWorldSwitchCompletesIntoPause)
	{
		StartupStage stage{};
		if (!stage.Initialize(/*withStarts*/ true, /*withClock*/ true))
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AddExperience(kExperienceGuid, "", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().projectDefaultRules = String{ u8"ZenManaged.SelfTest.ProbeRules" };
		stage.AttachProbe();
		ASSERT_TRUE(stage.TickUntil("update-ran"));

		// 止まっている間は、条件が満たされても WaitUntil は再開しない。
		stage.Clock().SetPauseRequested(true);
		stage.Tick();
		(void)stage.world.CreateEntity("switch-world");
		for (int i = 0; i < 10; ++i)
		{
			stage.Tick();
		}
		EXPECT_EQ(FindAllByName(stage.world, "StartupBody").size(), 1u) << "Pause 中に World の切り替えが始まった";
		EXPECT_FALSE(Has(stage.world, "world-switched"));

		// 解除 → 切り替えが始まる(門が閉じる)。準備(ProbeRules.OnPrepareAsync)は "hold-startup" が消えるまで待つ
		// (無いと条件が既に満たされていて、解除したフレームの中で切り替えが最後まで終わる)。
		// 切り替え中に Pause を出す = 予約。準備が終わった瞬間に止まる。
		(void)stage.world.CreateEntity("hold-startup");
		stage.Clock().SetPauseRequested(false);
		stage.Tick();
		EXPECT_FALSE(stage.GameplayOpen()); // 切り替えの準備中
		stage.Clock().SetPauseRequested(true);
		EXPECT_TRUE(stage.Clock().IsPauseReserved());
		stage.Remove("hold-startup");
		for (int i = 0; i < 20; ++i)
		{
			stage.Tick();
		}
		EXPECT_TRUE(stage.GameplayOpen());
		EXPECT_TRUE(stage.Clock().IsPauseEffective());
		EXPECT_EQ(FindAllByName(stage.world, "StartupBody").size(), 2u); // 新しい World の初回スポーンは済んだ
		EXPECT_FALSE(Has(stage.world, "world-switched")) << "準備完了の瞬間に呼び出し元の続きが走った";

		stage.Clock().RequestSteps(1);
		stage.Tick();
		EXPECT_TRUE(Has(stage.world, "world-switched"));
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, GameRulesFieldsCarryOverByNameAndType)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			FAIL() << "ZenManaged.dll が見つかりません。";
		}
		stage.AttachProbe(kCarryOverProbeType); // 構成なし → すぐ Ready → OnSimulate で Capture / Apply を確かめる
		ASSERT_TRUE(stage.TickUntil("carry-ok"));
		stage.ExpectNoFailures();
	}
}
