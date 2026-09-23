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
#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnInput/PlayerInputRegistry.h>

#include <cstddef>
#include <cstdint>
#include <cstring>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>

// ゲームフレームワーク v1 の起動の契約(GameFramework.md §2・§4〜§6・§9)を実 CoreCLR 経由で検証する:
//  - 準備(GameRules.OnPrepareAsync)が終わるまで通常のスクリプトの OnSimulate / Update が始まらない。準備完了の時点で参加者と初回の Body が揃う
//  - GameRules の決め方(Experience の指定 → プロジェクトの既定 → エンジン標準)と、解決できない型での起動の失敗
//  - ChoosePlayerStart の上書き・既定の選び方・自動リスポーン・World の切り替え(参加者は重複しない)
// C# 側は SelfTest/GameStartupProbeScript.cs。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.GameStartupProbeScript" };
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
			uint32_t magic{ 0x5A504642u }; // 'ZPFB'
			uint32_t version{ 4 };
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
			SaveTagged(writer, transform);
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

			[[nodiscard]] bool Initialize()
			{
				if (!host.Initialize(ScriptHostDesc{}))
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
				world.Subsystems().Register<WorldInputAttachment>(&registry, &resources);
				world.Subsystems().Register<WorldCameraAttachment>();
				world.Subsystems().Register<WorldGameSettings>();
				if (!world.Subsystems().Initialize())
				{
					return false;
				}
				MakeStart("StartExact", 1.0f, 0);
				MakeStart("StartAny", 5.0f, kAnyPlayerStartIndex);
				sink = host.CreateSink();
				return true;
			}

			~StartupStage()
			{
				if (sink)
				{
					sink->OnScriptDetached(probe, StringView{ kProbeType });
					sink.reset();
				}
				host.Shutdown(); // 操作権の解放(入力の結線)を添付が生きているうちに
				world.Subsystems().Deinitialize();
			}

			StartupStage(const StartupStage&) = delete;
			StartupStage& operator=(const StartupStage&) = delete;

			/** Experience(ExperienceDefinition の ScriptData)を登録する。 */
			void AddExperience(const Guid& id, const std::string& rules, const bool autoRespawn)
			{
				ZtfsDocument values{};
				if (!rules.empty())
				{
					values.Text("Rules", rules);
				}
				values.Asset("DefaultBody", kBodyPrefabGuid);
				values.Int("LocalParticipants", 1);
				values.Bool("AutoRespawn", autoRespawn);
				ResScriptData data{};
				data.SetSourceGuid(id);
				data.SetData(u8"ZenManaged.ExperienceDefinition", values.Bytes());
				(void)resources.AddProcedural<ResScriptData>(std::move(data));
			}

			[[nodiscard]] WorldGameSettings& Settings() { return *world.Subsystems().Get<WorldGameSettings>(); }

			void AttachProbe()
			{
				probe = world.CreateEntity("probe");
				world.GetEntity(probe)->AddComponent(new TransformComponent{});
				sink->OnScriptAttached(probe, StringView{ kProbeType }, {}); // play 中の attach → 起動が始まる
			}

			void Tick()
			{
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = ++frame });
				world.FlushPendingDestroys();
			}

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
			std::unique_ptr<ScriptComponentSink> sink{};
			EntityHandle probe{};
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
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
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
		// 準備中: 通常のスクリプトは動かず、参加者の Body もまだ無い。
		EXPECT_FALSE(Has(stage.world, "simulate-started"));
		EXPECT_FALSE(Has(stage.world, "update-ran"));
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());

		stage.Remove("hold-startup");
		ASSERT_TRUE(stage.TickUntil("simulate-started"));
		ASSERT_TRUE(stage.TickUntil("update-ran"));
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
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		constexpr Guid kBroken{ 0xE2, 0x7 };
		stage.AddExperience(kExperienceGuid, "", false);
		stage.AddExperience(kBroken, "Game.NoSuchRules", false);
		stage.Settings().projectExperience = kExperienceGuid;
		stage.Settings().levelExperience = kBroken; // レベル > プロジェクト

		stage.AttachProbe();
		for (int i = 0; i < 10; ++i)
		{
			stage.Tick();
		}
		EXPECT_FALSE(Has(stage.world, "simulate-started"));
		EXPECT_FALSE(Has(stage.world, "update-ran"));
		EXPECT_TRUE(FindAllByName(stage.world, "StartupBody").empty());
		stage.ExpectNoFailures();
	}

	TEST(ScriptGameStartupTest, EngineDefaultRulesChooseExactStartAndAutoRespawn)
	{
		StartupStage stage{};
		if (!stage.Initialize())
		{
			GTEST_SKIP() << "ZenManaged.dll が見つかりません。";
		}
		constexpr Guid kRespawning{ 0xE3, 0x7 };
		stage.AddExperience(kRespawning, "", true);
		stage.Settings().launchExperience = kRespawning; // 起動時の指定(ルールの指定なし・プロジェクトの既定なし → エンジン標準)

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
}
