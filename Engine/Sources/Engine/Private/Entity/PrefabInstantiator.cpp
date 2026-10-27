#include <ZnEngine/Entity/PrefabInstantiator.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Components/ScriptComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/ComponentValues.h> // 値を読む唯一の入口(SceneSync と共通)
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnFileSystem/Archive.h>

#include <cstdint>
#include <unordered_map>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPrefab, Info, All);

		/** 作った部品 1 個と、後で読む値(参照先を全部作ってから読むので控える)。 */
		struct PendingValues final
		{
			ComponentHandle component{};   // 作った個体(native / スクリプトのアンカー)
			std::vector<uint8_t> fields{}; // ZTFS v2 document(スクリプトは不透明な blob。空可 = 既定値)
			String typeName{};             // 診断用
		};

		/** cooked local id → ハンドル(ObjectRefResolver)を引き、引けなかった参照を数える(cooked に参照先が無い = Warning)。 */
		class CountingRefs final : public ObjectRefLookup
		{
		public:
			explicit CountingRefs(const ObjectRefLookup& inner) noexcept : _inner{ inner } {}
			[[nodiscard]] EntityHandle FindEntity(const uint64_t entityId) const override
			{
				const EntityHandle found{ _inner.FindEntity(entityId) };
				_missing += entityId != 0 && found == EntityHandle{} ? 1u : 0u;
				return found;
			}
			[[nodiscard]] ComponentHandle FindComponent(const uint64_t entityId, const uint64_t componentId) const override
			{
				const ComponentHandle found{ _inner.FindComponent(entityId, componentId) };
				_missing += componentId != 0 && !found.IsValid() ? 1u : 0u;
				return found;
			}
			[[nodiscard]] uint32_t Missing() const noexcept { return _missing; }

		private:
			const ObjectRefLookup& _inner;
			mutable uint32_t _missing{ 0 };
		};

		/** スクリプトの購読者のライフサイクルを、全個体の値と完成通知が揃うまで止める(途中で抜けても必ず閉じる)。 */
		class AttachBatchScope final
		{
		public:
			explicit AttachBatchScope(World& world) : _world{ world } { _world.BeginAttachBatch(); }
			~AttachBatchScope() { _world.EndAttachBatch(); }
			AttachBatchScope(const AttachBatchScope&) = delete;
			AttachBatchScope& operator=(const AttachBatchScope&) = delete;

		private:
			World& _world;
		};
	}

	namespace
	{
		/** cooked エンティティ列の実体化本体。rootTransform が null なら cooked のトランスフォームのまま(レベル)。 */
		PrefabSpawnResult SpawnCookedEntities(
			World& world,
			ResourceManager& resources,
			const Span<const std::byte> cooked,
			const EntityHandle parent,
			const WorldTransform* rootTransform,
			bool levelStableKeys);
	}

	PrefabSpawnResult SpawnPrefab(
		World& world,
		ResourceManager& resources,
		const ResPrefab& prefab,
		const EntityHandle parent,
		const WorldTransform& transform)
	{
		return SpawnCookedEntities(world, resources, prefab.CookedEntities(), parent, &transform, false);
	}

	PrefabSpawnResult SpawnLevel(World& world, ResourceManager& resources, const ResPrefab& level)
	{
		// レベル由来の個体は cooked の local id を安定キーにする(GameVerificationLoop.md §5.1。Prefab の実行時生成は通し番号のまま)。
		return SpawnCookedEntities(world, resources, level.CookedEntities(), EntityHandle{}, nullptr, true);
	}

	PrefabSpawnResult SpawnLevelChunk(World& world, ResourceManager& resources, const Span<const std::byte> cookedEntities)
	{
		return SpawnCookedEntities(world, resources, cookedEntities, EntityHandle{}, nullptr, true);
	}

	namespace
	{
	PrefabSpawnResult SpawnCookedEntities(
		World& world,
		ResourceManager& resources,
		const Span<const std::byte> cooked,
		const EntityHandle parent,
		const WorldTransform* rootTransform,
		const bool levelStableKeys)
	{
		PrefabSpawnResult result{};

		BinaryReader reader{ std::vector<std::byte>{ cooked.begin(), cooked.end() }, 0, kCookedEntitiesVersion };

		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		reader(magic, version);
		if (reader.HasError() || magic != kCookedEntitiesMagic || version != kCookedEntitiesVersion)
		{
			// 旧版(v4 = native の値が C++ タグ付きバイナリ)も読まない: 再 cook が要る(cook のキャッシュ鍵も版を含む)。
			ZEN_LOG(LogPrefab, Error, u8"cooked Prefab ではありません(マジック/バージョン不一致: {Version}。期待 {Expected})。再 cook してください。",
				version, kCookedEntitiesVersion);
			return result;
		}

		// 依存アセット(mesh/material 等)の Guid 一覧。Guid→パスの登録は供給側の責務
		// (エディタ経路では cook-on-resolve が RegisterAssetPath を先に送っている)ので、
		// ここでは読み飛ばす。将来プリロード(ResourceManager::RequestLoad)を挟むならこの一覧を使う。
		uint32_t dependencyCount{ 0 };
		reader(dependencyCount);
		for (uint32_t i{ 0 }; i < dependencyCount && !reader.HasError(); ++i)
		{
			Guid dependency{};
			reader(dependency.low, dependency.high);
		}
		if (reader.HasError())
		{
			ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(依存リスト)。");
			return result;
		}
		(void)resources; // 依存の解決は供給側。実体化はリソースを引かない(参照は Guid のまま入る)

		uint32_t entityCount{ 0 };
		reader(entityCount);

		// 2 段で組む(UE の SpawnActor → 値 → FinishSpawning / Unity の Instantiate と同じ順):
		//  ① 作る: 全 Entity と全部品(native / スクリプトのアンカー)を作り、cooked local id → ハンドルを登録する。
		//  ② 値を読む: 参照先が全部居るので、前方参照も含めてその場で引ける(ReadComponentValues。SceneSync と同じ読み口)。
		//  ③ 完成を通知し、最後にスクリプトのライフサイクルを呼ぶ(attach バッチの終了)。
		AttachBatchScope attachBatch{ world }; // スクリプトの購読者(どの World でも同じ)がライフサイクルを ③ まで止める
		std::vector<PendingValues> values{};

		// payload の id は **prefab-local**。spawn ごとの使い捨てマップで native EntityHandle へ写す。
		std::unordered_map<uint64_t, EntityHandle> localToNative{};
		localToNative.reserve(entityCount);
		// 参照プロパティ(EntityHandle / ComponentHandle)の cooked local id → ハンドル。
		ObjectRefResolver refs{};

		for (uint32_t i{ 0 }; i < entityCount; ++i)
		{
			uint64_t localId{ 0 };
			uint64_t parentLocalId{ 0 };
			int32_t index{ 0 };
			String name{};
			uint8_t visible{ 1 };
			reader(localId, parentLocalId, index, name, visible);
			if (reader.HasError())
			{
				ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(エンティティ {Index})。", i);
				return result;
			}

			// 親: prefab 内の親(先に生成済み = cook が親→子の順で並べている)。ルートは呼び出し側の parent。
			EntityHandle nativeParent{ parent };
			if (parentLocalId != 0)
			{
				const auto it{ localToNative.find(parentLocalId) };
				if (it != localToNative.end())
				{
					nativeParent = it->second;
				}
			}

			// Entity を作る入口は World::CreateEntity 1 つ(SceneSync・World の複製と同じ)。可視は永続のフラグだけ(EditorHidden は cooked に無い)。
			EntitySpawnDesc spawn{};
			spawn.name = std::string{ reinterpret_cast<const char*>(name.GetData()), name.Len() };
			spawn.parent = nativeParent;
			spawn.index = index;
			spawn.visible = visible != 0;
			spawn.hasStableKey = levelStableKeys;
			spawn.stableKeyKind = Entity::StableKeyKind::Level;
			spawn.stableKey = localId;
			const EntityHandle id{ world.CreateEntity(spawn) };
			localToNative.emplace(localId, id);
			refs.RegisterEntity(localId, id);
			result.entities.push_back(id);

			Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr)
			{
				return result; // ありえないが、壊れた World には触らない
			}

			uint32_t componentCount{ 0 };
			reader(componentCount);
			for (uint32_t c{ 0 }; c < componentCount && !reader.HasError(); ++c)
			{
				String typeName{};
				uint64_t componentLocalId{ 0 };
				reader(typeName, componentLocalId);

				// record の種類は cooked が明示する(スクリプト = 型名 "ScriptComponent" + managed の型名 + blob)。
				const bool isScript{ typeName.ToView() == StringView{ ScriptComponent::StaticTypeInfo().GetName() } };
				ComponentClass componentClass{};
				String scriptType{};
				if (isScript)
				{
					reader(scriptType);
					componentClass = ComponentClass::Script(scriptType.ToView());
				}
				else
				{
					// C++ の型は登録簿で引く。知らない型(cook ツールとランタイムの型の不一致。例: プラグインの未ロード)は
					// SceneSync と同じく寛容に読み飛ばす(record は長さ前置)。
					componentClass = ComponentClass{ TypeRegistry::Get().FindByName(typeName.ToView()) };
				}
				std::vector<uint8_t> fields{};
				reader(fields);
				if (reader.HasError())
				{
					break; // 下の HasError で報告する
				}
				if (!componentClass.IsValid())
				{
					ZEN_LOG(LogPrefab, Warning, u8"未知のコンポーネント型です(skip): {Type}", typeName.GetData());
					continue;
				}

				// record 1 個 = 個体 1 個(同じ型が既に付いていても足す。型で upsert すると同型の 2 個目が 1 個目へ潰れる)。
				EntityComponent* component{ entity->CreateComponent(componentClass) };
				if (component == nullptr)
				{
					continue; // DisallowMultiple の衝突(実型違い)。CreateComponent が Warning を出している
				}
				refs.RegisterComponent(componentLocalId, component->GetComponentHandle());
				values.push_back(PendingValues{ component->GetComponentHandle(), std::move(fields),
					isScript ? std::move(scriptType) : std::move(typeName) });
			}

			if (reader.HasError())
			{
				ZEN_LOG(LogPrefab, Error, u8"cooked Prefab が壊れています(コンポーネント)。");
				return result;
			}
		}

		if (result.entities.empty())
		{
			return result;
		}
		result.root = result.entities.front();

		// ② 値を読む(参照先は全部居る)。アセット参照のルート要求はしない(= ImportMap が閉包を運ぶ)。
		const CountingRefs countingRefs{ refs };
		const ComponentValueSource source{ &countingRefs, nullptr };
		for (const PendingValues& pending : values)
		{
			EntityComponent* const component{ pending.component.Resolve(world) };
			if (component == nullptr)
			{
				continue;
			}
			const Span<const std::byte> document{ reinterpret_cast<const std::byte*>(pending.fields.data()), pending.fields.size() };
			if (!ReadComponentValues(component, component->GetTypeInfo(), document, source))
			{
				ZEN_LOG(LogPrefab, Error, u8"コンポーネントの値が壊れています: {Type}", pending.typeName.GetData());
				return result;
			}
		}
		if (countingRefs.Missing() != 0)
		{
			ZEN_LOG(LogPrefab, Warning, u8"解決できない参照プロパティが {Count} 件あります(参照先が cooked に含まれていません)。",
				countingRefs.Missing());
		}

		// ルートのワールド TRS を適用する(親がある場合はローカルとして扱う ── 呼び出し側の意図に合わせて
		// 「ここに置く」を素直に実現する。親付き spawn で厳密な世界座標が要るなら呼び出し側で逆合成する)。
		// レベル(rootTransform == nullptr)は cooked の値のまま。
		if (rootTransform != nullptr)
		{
			if (Entity* root{ world.GetEntity(result.root) })
			{
				if (TransformComponent* transformComponent{ root->FindComponentByType<TransformComponent>() })
				{
					transformComponent->SetLocalTransform(rootTransform->translation, rootTransform->rotation, rootTransform->scale);
				}
			}
		}

		// ③ **完成**を通知する(component が全て付き、値も入った後)。描画 binding はこれで追従する
		// = Engine は Renderer を知らないままでよい。スクリプトのライフサイクルは attachBatch の終わり(この関数を出るとき)。
		for (const EntityHandle id : result.entities)
		{
			world.NotifyEntityReady(id);
		}
		return result;
	}
	}
}
