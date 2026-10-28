#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <ZnEngine/Entity/PrefabInstantiator.h> // kCookedEntitiesMagic / Version
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <ZnCore/Strings/String.h>
#include <ZnCore/Containers/Span.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnEngine/Assets/ResInputMappingContext.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Camera/CameraDirector.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnEngine/Components/PlayerInputComponent.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Input/WorldInputAttachment.h>
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnInput/InputSettings.h>
#include <ZnInput/InputArbiter.h>
#include <ZnInput/PlayerInputRegistry.h>

#include <initializer_list>
#include <memory>
#include <string>
#include <string_view>
#include <utility>
#include <vector>
#include "ScriptTestManagedDirectory.h"

// GameFramework.md §8 の受け入れシナリオ(徒歩→乗り物 / 死亡→再生成 / Play 停止→再開 / ロード途中で停止)と
// Body 生成の失敗の区別(開始地点が無ければ原点へ置かない)を
// 実 CoreCLR 経由で検証する。C# 側は SelfTest/GameSessionProbeScript.cs。進行はマーカ Entity の受け渡し:
// C++ が "phase:N" を置いて play を始め、C# が "step:名前" を置いたら C++ が native 状態(入力の結線・カメラ)を
// 確かめてマーカを消す。C# 内の期待外れは "fail:理由" として残る。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kProbeType[]{ u8"ZenManaged.SelfTest.GameSessionProbeScript" };
		constexpr Guid kBodyPrefabGuid{ 0xB0D1, 0x2 }; // C# GameSessionProbeScript.BodyPrefab と一致
		constexpr Guid kWalkId{ 0x71u, 0x3u };
		constexpr Guid kDriveId{ 0x72u, 0x3u };
		constexpr Guid kCommonId{ 0x73u, 0x3u };

		TResourcePtr<ResInputMappingContext> MakeContext(ResourceManager& resources, const char8_t* name, const Guid& id)
		{
			input::InputSettings settings{};
			settings.actions.push_back(input::InputActionDesc{ .name = u8"Move", .valueType = input::InputActionValueType::Axis2D });
			input::InputContextDesc context{};
			context.name = name;
			settings.contexts.push_back(std::move(context));
			ResInputMappingContext res{};
			res.SetSourceGuid(id);
			res.SetSettings(std::move(settings));
			return resources.AddProcedural(std::move(res));
		}

		PlayerInputComponent* MakePlayerInput(std::initializer_list<Guid> contexts)
		{
			auto* const component{ new PlayerInputComponent{} };
			for (const Guid& id : contexts)
			{
				component->Contexts().Add(TResourcePtr<ResInputMappingContext>{ id }); // 未解決参照(attachment が TryGet で引く)
			}
			return component;
		}

		/** Body(PlayerInputComponent)+ 子のカメラ。 */
		EntityHandle MakeBody(World& world, const char* name, const char* cameraName, std::initializer_list<Guid> contexts)
		{
			const EntityHandle body{ world.CreateEntity(name) };
			world.GetEntity(body)->AddComponent(new TransformComponent{});
			world.GetEntity(body)->AddComponent(MakePlayerInput(contexts));
			const EntityHandle camera{ world.CreateEntity(cameraName) };
			world.GetEntity(camera)->AddComponent(new TransformComponent{});
			world.GetEntity(camera)->AddComponent(new CameraComponent{});
			EXPECT_TRUE(world.SetParent(camera, body));
			world.NotifyEntityReady(body); // 結線層(入力の要求)は Ready で拾う
			world.NotifyEntityReady(camera);
			return body;
		}

		/** 再生成用の cooked Body prefab(ルート 1 個: Transform + PlayerInput(Walk, Common))。 */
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
			String name{ u8"SpawnedBody" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 2 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			{
				String type{ u8"TransformComponent" };
				uint64_t componentLocalId{ 0 };
				writer(type, componentLocalId);
				TransformComponent transform{};
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
			}
			{
				String type{ u8"PlayerInputComponent" };
				uint64_t componentLocalId{ 0 };
				writer(type, componentLocalId);
				std::unique_ptr<PlayerInputComponent> input{ MakePlayerInput({ kWalkId, kCommonId }) };
				{ std::vector<std::byte> cookedFields{ WriteComponentValues(*input) }; writer(cookedFields); }
			}
			const Span<const std::byte> data{ writer.GetData() };
			return std::vector<std::byte>{ data.begin(), data.end() };
		}

		[[nodiscard]] EntityHandle FindByName(World& world, const std::string_view name)
		{
			for (Entity& entity : world.Entities())
			{
				if (entity.GetName() == name)
				{
					return entity.GetId();
				}
			}
			return EntityHandle{};
		}

		[[nodiscard]] std::vector<std::string> CollectFailures(World& world)
		{
			std::vector<std::string> failures{};
			for (Entity& entity : world.Entities())
			{
				const std::string& name{ entity.GetName() };
				if (name.starts_with("fail:"))
				{
					failures.emplace_back(name);
				}
			}
			return failures;
		}

		struct Harness final
		{
			World& world;
			TickScheduler& scheduler;
			uint64_t frame{ 0 };

			void Tick()
			{
				scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = 1.0f / 60.0f, .frameNumber = ++frame });
				world.FlushPendingDestroys(); // 破棄の同期点(フレーム末)
			}

			/** name の Entity が現れるまで回す(最大 maxFrames)。 */
			[[nodiscard]] bool TickUntil(const std::string_view name, const int maxFrames = 30)
			{
				for (int i = 0; i < maxFrames; ++i)
				{
					if (FindByName(world, name).raw != 0)
					{
						return true;
					}
					Tick();
				}
				return FindByName(world, name).raw != 0;
			}

			/** C# の検証点を確認済みにする(マーカを消す → 次フレームで C# が進む)。 */
			void Acknowledge(const std::string_view name)
			{
				world.DestroyEntity(FindByName(world, name));
				world.FlushPendingDestroys();
			}

			void SetPhase(const int phase)
			{
				for (int i = 1; i <= 3; ++i)
				{
					const std::string marker{ "phase:" + std::to_string(i) };
					if (const EntityHandle id{ FindByName(world, marker) }; id.raw != 0)
					{
						world.DestroyEntity(id);
					}
				}
				world.FlushPendingDestroys();
				(void)world.CreateEntity(("phase:" + std::to_string(phase)).c_str());
			}
		};
	}

	TEST(ScriptGameSessionTest, PossessRespawnAndPlayRestartKeepOwnershipAndCleanupExplicit)
	{
		World world{};
		TickScheduler scheduler{};
		ScriptHost host{ world, scheduler };
		if (!host.Initialize(zen::test::ScriptTestHostDesc()))
		{
			FAIL() << "ZenManaged.dll が見つかりません(dotnet build Engine/Sources/Managed/ZenManaged)。";
		}

		ResourceManager resources{};
		host.SetResourceManager(resources);
		input::PlayerInputRegistry registry{};
		ASSERT_EQ(registry.Add(input::PlayerInputDesc{ .keyboardMouse = true, .gamepadMask = 0x01 }), 0);
		input::InputArbiter arbiter{ registry };
		const TResourcePtr<ResInputMappingContext> walk{ MakeContext(resources, u8"Walk", kWalkId) };
		const TResourcePtr<ResInputMappingContext> drive{ MakeContext(resources, u8"Drive", kDriveId) };
		const TResourcePtr<ResInputMappingContext> common{ MakeContext(resources, u8"Common", kCommonId) };
		ASSERT_TRUE(walk && drive && common);
		{
			ResPrefab prefab{};
			prefab.SetSourceGuid(kBodyPrefabGuid);
			const std::vector<std::byte> cooked{ BuildBodyPrefab() };
			prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
			(void)resources.AddProcedural<ResPrefab>(std::move(prefab));
		}

		world.Subsystems().Register<WorldInputAttachment>(&arbiter, &resources);
		world.Subsystems().Register<WorldCameraAttachment>();
		ASSERT_TRUE(world.Subsystems().Initialize());
		world.Subsystems().BeginPlay(); // 入力の要求は Play 中だけ積まれる(EngineLoop と同じ順: 添付の BeginPlay → スクリプトの Play)
		WorldInputAttachment* const input{ world.Subsystems().Get<WorldInputAttachment>() };
		CameraDirector& camera{ world.Subsystems().Get<WorldCameraAttachment>()->MainDirector() };
		input::InputMappingSet& mappings{ registry.Get(0)->Mappings() };

		// ローカルプレイヤー 0 番の開始地点(1 番は置かない=開始地点が無い場合の検証)。
		{
			const EntityHandle start{ world.CreateEntity("Start0") };
			auto* const transform{ new TransformComponent{} };
			transform->SetLocalTransform(Vector3f{ 3.0f, 0.0f, 4.0f }, Quaternion{ 0.0f, 0.0f, 0.0f, 1.0f }, Vector3f{ 1.0f, 1.0f, 1.0f });
			world.GetEntity(start)->AddComponent(transform);
			auto* const point{ new PlayerStartComponent{} };
			point->SetPlayerIndex(0);
			world.GetEntity(start)->AddComponent(point);
		}
		const EntityHandle walker{ MakeBody(world, "Walker", "WalkerCam", { kWalkId, kCommonId }) };
		const EntityHandle vehicle{ MakeBody(world, "Vehicle", "VehicleCam", { kDriveId, kCommonId }) };
		const EntityHandle walkerCam{ FindByName(world, "WalkerCam") };
		const EntityHandle vehicleCam{ FindByName(world, "VehicleCam") };

		Harness harness{ world, scheduler };
		harness.SetPhase(1);
		const std::unique_ptr<ScriptComponentSink> sink{ host.CreateSink() };
		const EntityHandle probe{ world.CreateEntity("probe") };
		sink->OnScriptAttached(probe, StringView{ kProbeType }, {}); // play 中の attach = OnSimulate 起動

		// ---- 徒歩: Walker の入力とカメラ ----
		ASSERT_TRUE(harness.TickUntil("step:walker"));
		EXPECT_TRUE(input->IsActive(walker));
		EXPECT_TRUE(mappings.IsContextActive(kWalkId));
		EXPECT_TRUE(mappings.IsContextActive(kCommonId));
		EXPECT_FALSE(mappings.IsContextActive(kDriveId));
		EXPECT_EQ(camera.Target(), walkerCam); // Body の子孫の CameraComponent
		harness.Acknowledge("step:walker");

		// ---- 操作権とは別の入力(AttachInput): 乗り物の文脈が徒歩のまま積まれ、降ろせば戻る ----
		ASSERT_TRUE(harness.TickUntil("step:attached"));
		EXPECT_TRUE(input->IsActive(walker));
		EXPECT_TRUE(input->IsActive(vehicle));
		EXPECT_TRUE(mappings.IsContextActive(kWalkId));
		EXPECT_TRUE(mappings.IsContextActive(kDriveId));
		EXPECT_TRUE(mappings.IsContextActive(kCommonId));
		EXPECT_EQ(camera.Target(), walkerCam); // カメラは操作権のまま
		harness.Acknowledge("step:attached");
		ASSERT_TRUE(harness.TickUntil("step:detached"));
		EXPECT_TRUE(input->IsActive(walker));
		EXPECT_FALSE(input->IsActive(vehicle));
		EXPECT_FALSE(mappings.IsContextActive(kDriveId));
		EXPECT_TRUE(mappings.IsContextActive(kCommonId)); // 共通文脈は徒歩の分で残る
		harness.Acknowledge("step:detached");

		// ---- 乗り物: 旧 Body の入力が外れ、共通コンテキストは残る ----
		ASSERT_TRUE(harness.TickUntil("step:vehicle"));
		EXPECT_FALSE(input->IsActive(walker));
		EXPECT_TRUE(input->IsActive(vehicle));
		EXPECT_FALSE(mappings.IsContextActive(kWalkId));
		EXPECT_TRUE(mappings.IsContextActive(kDriveId));
		EXPECT_TRUE(mappings.IsContextActive(kCommonId));
		EXPECT_EQ(camera.Target(), vehicleCam);
		harness.Acknowledge("step:vehicle");

		ASSERT_TRUE(harness.TickUntil("step:walker-again"));
		EXPECT_TRUE(input->IsActive(walker));
		EXPECT_FALSE(input->IsActive(vehicle));
		EXPECT_FALSE(mappings.IsContextActive(kDriveId));
		EXPECT_EQ(camera.Target(), walkerCam);
		harness.Acknowledge("step:walker-again");

		// ---- 死亡→再生成: 消えた Body の結線は外れ、新しい Body(prefab)が結線される ----
		ASSERT_TRUE(harness.TickUntil("step:respawned"));
		EXPECT_EQ(world.GetEntity(walker), nullptr);
		EXPECT_FALSE(input->IsActive(walker));
		const EntityHandle spawned{ FindByName(world, "SpawnedBody") };
		ASSERT_NE(spawned.raw, 0u);
		// 開始地点(3, 0, 4)に置かれている。場所を明示した方(7, 0, 0)は C# が破棄済み。
		EXPECT_FLOAT_EQ(world.GetEntity(spawned)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX(), 3.0f);
		EXPECT_FLOAT_EQ(world.GetEntity(spawned)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetZ(), 4.0f);
		EXPECT_TRUE(input->IsActive(spawned));
		EXPECT_TRUE(mappings.IsContextActive(kWalkId));
		EXPECT_TRUE(mappings.IsContextActive(kCommonId));
		harness.Acknowledge("step:respawned");
		ASSERT_TRUE(harness.TickUntil("done:1"));

		// ---- Play 停止: セッションの結線が全部外れる ----
		host.SetPlayMode(false);
		world.Subsystems().EndPlay();
		EXPECT_EQ(input->ActivatedCount(), 0u);
		EXPECT_FALSE(input->IsActive(spawned));
		EXPECT_EQ(mappings.ContextCount(), 0u);

		// ---- 再開: 新しいセッション。ロード待ちの途中で停止 ----
		harness.SetPhase(2);
		host.SetPlayMode(true);
		world.Subsystems().BeginPlay();
		ASSERT_TRUE(harness.TickUntil("loading"));
		EXPECT_TRUE(input->IsActive(vehicle));
		harness.Tick();
		host.SetPlayMode(false); // 待機中の継続はキャンセル(finally は走る)→ スコープ解放
		world.Subsystems().EndPlay();
		EXPECT_NE(FindByName(world, "finally-ran").raw, 0u);
		EXPECT_FALSE(input->IsActive(vehicle));
		EXPECT_EQ(input->ActivatedCount(), 0u);

		// ---- もう一度再開: 前のセッションの続きは走らず、参加者も持ち越さない ----
		harness.SetPhase(3);
		host.SetPlayMode(true);
		world.Subsystems().BeginPlay();
		ASSERT_TRUE(harness.TickUntil("done:3"));
		for (int i = 0; i < 3; ++i)
		{
			harness.Tick();
		}
		EXPECT_EQ(input->ActivatedCount(), 0u);
		int spawnedCount{ 0 };
		for (Entity& entity : world.Entities())
		{
			spawnedCount += entity.GetName() == "SpawnedBody" ? 1 : 0;
		}
		EXPECT_EQ(spawnedCount, 1); // 停止後の SpawnBody は走っていない

		for (const std::string& failure : CollectFailures(world))
		{
			ADD_FAILURE() << "C# 側の期待外れ: " << failure;
		}

		sink->OnScriptDetached(probe, StringView{ kProbeType });
		world.Subsystems().Deinitialize();
		host.Shutdown();
	}
}
