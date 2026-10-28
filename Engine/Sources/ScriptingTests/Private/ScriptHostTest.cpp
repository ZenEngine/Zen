#include <ZnEngine/Entity/ComponentValues.h> // WriteComponentValues(cooked の値 = ZTFS v2)
#include <cstdint>
#include <ZnEngine/Entity/EntityHandle.h>
#include <gtest/gtest.h>

#include <ZnScripting/ScriptHost.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEngine/Assets/ResPrefab.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldClone.h> // CloneWorld / EntityHandleRemap(二世界 PIE 移送テスト)
#include <ZnEngine/Scripting/ScriptComponentSink.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <vector>

#include <cstddef>
#include <memory>
#include <string>
#include <string_view>
#include "ScriptTestManagedDirectory.h"

// CoreCLR ホスト(ScriptHost)の実ランタイム検証。ZenManaged.dll はテストのビルド前に、テスト専用の
// <テスト exe の場所>/managed-tests へ作られる(ScriptingTests.sharpmake.cs / ScriptTestManagedDirectory.h)。無ければ失敗。
// スクリプトは ZenManaged 組み込みの SelfTest スクリプト(+X へ Speed*dt 移動)を使い、
// attach → Update ディスパッチ → transform 書き戻し → detach の一巡を C++ 側から観測する。
namespace zen::test
{
	namespace
	{
		constexpr char8_t kSelfTestType[]{ u8"ZenManaged.SelfTest.SelfTestScript" };
		constexpr char8_t kPlayWorldProbeType[]{ u8"ZenManaged.SelfTest.PlayWorldProbeScript" };

		[[nodiscard]] EntityHandle FindRemapped(const std::vector<EntityHandleRemap>& remap, const EntityHandle src)
		{
			for (const EntityHandleRemap& pair : remap)
			{
				if (pair.src == src)
				{
					return pair.dst;
				}
			}
			return EntityHandle{};
		}

		[[nodiscard]] bool HasEntityNamed(World& world, const std::string_view name)
		{
			for (Entity& entity : world.Entities())
			{
				if (entity.GetName() == name)
				{
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] float GameTranslationX(World& world, const EntityHandle id)
		{
			return world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
		}

		// StructValueTaggedCodec(C#)が書く ZTFS v2 document と同一バイト列: { Speed: Single 2.0f }。
		// [magic 'ZTFS'][ver 2][nameLen 5]["Speed"][wire Fixed32][len 4][2.0f]
		constexpr uint8_t kSpeedTwoBlob[]{
			0x5A, 0x54, 0x46, 0x53, // 'ZTFS' (LE u32 0x5346545A)
			0x02, 0x00,             // version 2
			0x05, 'S', 'p', 'e', 'e', 'd',
			0x04,                   // wire Fixed32
			0x04,                   // value length
			0x00, 0x00, 0x00, 0x40, // 2.0f
		};

		// cooked Prefab('ZPFB' v4): ルート 1 個 = TransformComponent + SelfTestScript(cook した値 Speed=2.0)。
		[[nodiscard]] std::vector<std::byte> BuildCookedPrefabWithScript()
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
			String name{ u8"spawned-with-script" };
			uint8_t visible{ 1 };
			uint32_t componentCount{ 2 };
			writer(localId, parentLocalId, index, name, visible, componentCount);
			String transformType{ u8"TransformComponent" };
			uint64_t transformLocalId{ 0 };
			writer(transformType, transformLocalId);
			TransformComponent transform{};
			{ std::vector<std::byte> cookedFields{ WriteComponentValues(transform) }; writer(cookedFields); }
			String scriptRecordType{ ScriptComponent::StaticTypeInfo().GetName() };
			uint64_t scriptLocalId{ 0 };
			String scriptType{ kSelfTestType };
			std::vector<uint8_t> fields{ std::begin(kSpeedTwoBlob), std::end(kSpeedTwoBlob) };
			writer(scriptRecordType, scriptLocalId, scriptType, fields);
			const Span<const std::byte> data{ writer.GetData() };
			return std::vector<std::byte>{ data.begin(), data.end() };
		}

		[[nodiscard]] ResPrefab MakePrefabWithScript()
		{
			ResPrefab prefab{};
			prefab.SetSourceGuid(Guid{ 0xFAB, 0x2 });
			const std::vector<std::byte> cooked{ BuildCookedPrefabWithScript() };
			prefab.SetCookedEntities(Span<const std::byte>{ cooked.data(), cooked.size() });
			return prefab;
		}

		class ScriptHostTest : public ::testing::Test
		{
		protected:
			void SetUp() override
			{
				_host = std::make_unique<ScriptHost>(_world, _scheduler);
				if (!_host->Initialize(zen::test::ScriptTestHostDesc()))
				{
					_host.reset();
					// ZenManaged.dll は ScriptingTests のビルド前に作られる(ScriptingTests.sharpmake.cs)。無い・初期化できないのは失敗。
					FAIL() << "ScriptHost の初期化に失敗しました(ZenManaged.dll が見つからないか、読み込めません)。";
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

			/** TransformComponent 付きエンティティを作る。 */
			[[nodiscard]] EntityHandle CreateTransformEntity()
			{
				const EntityHandle id{ _world.CreateEntity("script-test") };
				_world.GetEntity(id)->AddComponent(new TransformComponent());
				return id;
			}

			void TickUpdate(float deltaSeconds)
			{
				_scheduler.Tick(TickGroup::Update, TickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = ++_frame });
			}

			[[nodiscard]] float TranslationX(EntityHandle id)
			{
				return _world.GetEntity(id)->FindComponentByType<TransformComponent>()->GetLocalTranslation().GetX();
			}

			World _world{};
			TickScheduler _scheduler{};
			std::unique_ptr<ScriptHost> _host{};
			std::unique_ptr<ScriptComponentSink> _sink{};
			uint64_t _frame{ 0 };
		};
	}

	TEST_F(ScriptHostTest, BuiltinScriptTypeIsRecognized)
	{
		EXPECT_TRUE(_sink->IsScriptType(StringView{ kSelfTestType }));
		EXPECT_FALSE(_sink->IsScriptType(StringView{ u8"Game.NoSuchScript" }));
	}

	TEST_F(ScriptHostTest, AttachUpdateMovesEntityAndDetachStops)
	{
		const EntityHandle id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType }, {}); // 既定 Speed=1

		TickUpdate(0.5f);
		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // 1.0 * (0.5+0.5)

		_sink->OnScriptDetached(id, StringView{ kSelfTestType });
		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // detach 後は動かない
	}

	TEST_F(ScriptHostTest, ZtbsBlobAppliesProperties)
	{
		const EntityHandle id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(kSpeedTwoBlob), sizeof(kSpeedTwoBlob) });

		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // Speed=2.0 * 0.5

		// upsert 再送(プロパティ編集の経路): 同じ (entity, type) へ blob 再適用。インスタンスは増えない。
		_sink->OnScriptAttached(id, StringView{ kSelfTestType },
			Span<const std::byte>{ reinterpret_cast<const std::byte*>(kSpeedTwoBlob), sizeof(kSpeedTwoBlob) });
		TickUpdate(0.25f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.5f); // +2.0*0.25(二重 attach なら +1.0 になる)
	}

	TEST_F(ScriptHostTest, EntityDestroyedDetachesScripts)
	{
		const EntityHandle id{ CreateTransformEntity() };
		_sink->OnScriptAttached(id, StringView{ kSelfTestType }, {});
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f);

		// 直接 DestroyEntity するだけで WorldObserver(sink)が managed を追従させる(手動通知なし)。
		_world.DestroyEntity(id);
		_world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		TickUpdate(1.0f); // detach 済み=Update は呼ばれない(残っていれば GetLocalTransform false の空回り)
	}

	// 二世界 PIE(item 2): EnterPlay で編集世界のスクリプトが複製 game world 側へ移送され、play 中は
	// game 側の複製エンティティを動かす(編集世界は凍結)。ExitPlay で編集世界のスクリプトが復元される。
	// ScriptComponent は値を持たず、真実は managed 保持の blob → 退避 blob からの再生成で往復する。
	TEST_F(ScriptHostTest, EnterPlayMigratesScriptsToClonedGameWorldAndExitRestores)
	{
		const EntityHandle editorId{ CreateTransformEntity() };
		_sink->OnScriptAttached(editorId, StringView{ kSelfTestType }, {}); // 既定 Speed=1

		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(editorId), 1.0f); // 編集世界で 1 tick(baseline)

		// 編集世界を複製 → 実行モードへ(スクリプトを game 側の対応エンティティへ移送)。
		World gameWorld{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(_world, gameWorld) };
		ASSERT_FALSE(remap.empty());
		EntityHandle gameId{};
		for (const EntityHandleRemap& pair : remap)
		{
			if (pair.src == editorId)
			{
				gameId = pair.dst;
			}
		}
		ASSERT_NE(static_cast<uint64_t>(gameId), 0u);
		const auto gameX{ [&]
			{
				return gameWorld.GetEntity(gameId)->FindComponentByType<TransformComponent>()
					->GetLocalTranslation().GetX();
			} };
		EXPECT_FLOAT_EQ(gameX(), 1.0f); // clone は値もコピー(編集世界の 1.0)

		_host->EnterPlay(gameWorld, remap);

		// play 中の tick: 移送スクリプトは game 側を動かし、編集世界は凍結する。
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(gameX(), 2.0f);                 // game: 1.0 + Speed1*1.0
		EXPECT_FLOAT_EQ(TranslationX(editorId), 1.0f);  // 編集世界は動かない(インスタンス detach 済み)

		// 編集モードへ戻す: game 側は破棄、編集世界のスクリプトが復元される。
		_host->ExitPlay();
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(editorId), 1.0f);  // stop=edit mode → OnUpdate 停止(編集世界は凍結のまま)

		// 復元が実体を伴うことの確認: 再度 play にすると編集世界のスクリプトが動く(detach されたままなら不動)。
		_host->SetPlayMode(true);
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(editorId), 2.0f);  // 復元スクリプトが再び動く(1.0 + 1.0)
	}

	// 二世界 PIE 中の game world でも、World の直接操作(アンカーの追加/削除)が managed に届く
	// (EnterPlay で game world を購読する。複製は EnterPlay より前なので、複製されたアンカーを二重に生成しない)。
	TEST_F(ScriptHostTest, PlayWorldAnchorAddAndRemoveFollowObserver)
	{
		const EntityHandle editorId{ CreateTransformEntity() };
		World gameWorld{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(_world, gameWorld) };
		const EntityHandle gameId{ FindRemapped(remap, editorId) };
		ASSERT_NE(static_cast<uint64_t>(gameId), 0u);
		_host->EnterPlay(gameWorld, remap);

		auto* anchor{ new ScriptComponent() };
		anchor->SetScriptType(std::u8string{ kSelfTestType });
		gameWorld.GetEntity(gameId)->AddComponent(anchor); // → game world の observer → managed attach(既定 Speed=1)
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(GameTranslationX(gameWorld, gameId), 1.0f);

		gameWorld.GetEntity(gameId)->DestroyComponent(anchor->GetComponentHandle());
		gameWorld.FlushPendingDestroys();
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(GameTranslationX(gameWorld, gameId), 1.0f); // detach 済み=動かない

		_host->ExitPlay();
		_host->SetPlayMode(true); // managed の play 状態はプロセス内で共有=後続テストへ edit mode を持ち越さない
	}

	// 二世界 PIE 中に game world の Entity を破棄すると、移送されたスクリプトが切り離される。
	// C# の AddScript(アンカー追加 → observer 経由のインスタンス生成)も game world で成立する。
	TEST_F(ScriptHostTest, PlayWorldEntityDestroyDetachesScriptAndAddScriptWorks)
	{
		const EntityHandle editorId{ CreateTransformEntity() };
		_sink->OnScriptAttached(editorId, StringView{ kPlayWorldProbeType }, {});
		World gameWorld{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(_world, gameWorld) };
		const EntityHandle gameId{ FindRemapped(remap, editorId) };
		ASSERT_NE(static_cast<uint64_t>(gameId), 0u);
		_host->EnterPlay(gameWorld, remap);

		TickUpdate(1.0f); // probe が AddComponent<SelfTestScript>()
		EXPECT_TRUE(HasEntityNamed(gameWorld, "addscript:ok"));
		EXPECT_FALSE(HasEntityNamed(gameWorld, "addscript:null"));
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(GameTranslationX(gameWorld, gameId), 1.0f); // AddScript した SelfTestScript が動く

		gameWorld.DestroyEntity(gameId);
		gameWorld.FlushPendingDestroys();
		EXPECT_TRUE(HasEntityNamed(gameWorld, "removed-from-world")); // 破棄で OnRemovingFromWorld
		TickUpdate(1.0f); // 切り離し済み=破棄済み Entity への Update は呼ばれない

		_host->ExitPlay();
		_host->SetPlayMode(true); // managed の play 状態はプロセス内で共有=後続テストへ edit mode を持ち越さない
	}

	// cooked のスクリプトの値は、どの World へ spawn しても届く(LevelTransition.md §2.1)。
	// 値の運び手は World の購読(ScriptHost)で、ScriptComponentSink の登録の有無に依存しない。
	TEST_F(ScriptHostTest, EditorWorldPrefabSpawnCarriesCookedScriptValues)
	{
		ResourceManager resources{};
		const ResPrefab prefab{ MakePrefabWithScript() };
		const PrefabSpawnResult spawned{ SpawnPrefab(_world, resources, prefab, EntityHandle{}, WorldTransform{}) };
		ASSERT_NE(static_cast<uint64_t>(spawned.root), 0u);

		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(TranslationX(spawned.root), 1.0f); // cook した Speed=2.0 × 0.5(既定 Speed=1 なら 0.5)
	}

	// 編集世界に spawn した cooked の値は、Play の開始(複製 + managed インスタンスの移送)でも保たれる。
	TEST_F(ScriptHostTest, CookedScriptValuesSurvivePlayStartMigration)
	{
		ResourceManager resources{};
		const ResPrefab prefab{ MakePrefabWithScript() };
		const PrefabSpawnResult spawned{ SpawnPrefab(_world, resources, prefab, EntityHandle{}, WorldTransform{}) };
		ASSERT_NE(static_cast<uint64_t>(spawned.root), 0u);

		World gameWorld{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(_world, gameWorld) };
		const EntityHandle gameId{ FindRemapped(remap, spawned.root) };
		ASSERT_NE(static_cast<uint64_t>(gameId), 0u);
		_host->EnterPlay(gameWorld, remap);

		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(GameTranslationX(gameWorld, gameId), 1.0f); // cook した Speed=2.0 × 0.5(移送で値が失われていない)
		EXPECT_FLOAT_EQ(TranslationX(spawned.root), 0.0f);          // 編集世界は動かない

		_host->ExitPlay();
		_host->SetPlayMode(true); // managed の play 状態はプロセス内で共有=後続テストへ edit mode を持ち越さない
	}

	TEST_F(ScriptHostTest, PlayWorldPrefabSpawnCarriesCookedScriptValues)
	{
		World gameWorld{};
		const std::vector<EntityHandleRemap> remap{ CloneWorld(_world, gameWorld) };
		_host->EnterPlay(gameWorld, remap);

		ResourceManager resources{};
		const ResPrefab prefab{ MakePrefabWithScript() };
		const PrefabSpawnResult spawned{ SpawnPrefab(gameWorld, resources, prefab, EntityHandle{}, WorldTransform{}) };
		ASSERT_NE(static_cast<uint64_t>(spawned.root), 0u);

		TickUpdate(0.5f);
		EXPECT_FLOAT_EQ(GameTranslationX(gameWorld, spawned.root), 1.0f); // cook した Speed=2.0 × 0.5

		_host->ExitPlay();
		_host->SetPlayMode(true); // managed の play 状態はプロセス内で共有=後続テストへ edit mode を持ち越さない
	}

	TEST_F(ScriptHostTest, WorldObserverDrivesAnchorAttachAndDetach)
	{
		// sink の script API を一切直接呼ばず、ScriptComponent アンカーの直接 Add/Destroy(SceneSync を
		// 経ないゲームコード相当)だけで managed インスタンスが生成・破棄されることを確認する。
		const EntityHandle id{ CreateTransformEntity() };
		auto* anchor{ new ScriptComponent() };
		anchor->SetScriptType(std::u8string{ kSelfTestType });
		_world.GetEntity(id)->AddComponent(anchor); // → OnComponentAdded → managed attach(既定 Speed=1)

		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f);

		_world.GetEntity(id)->DestroyComponent(anchor->GetComponentHandle()); // → OnComponentRemoving → managed detach
		_world.FlushPendingDestroys(); // 同期点(破棄は遅延。テストは World の所有者として明示する)
		TickUpdate(1.0f);
		EXPECT_FLOAT_EQ(TranslationX(id), 1.0f); // 止まっている(通知が漏れていれば動き続ける)
	}
}
