#include <ZnEngine/Entity/PrefabInstantiator.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/TaggedSerialization.h>

#include <unordered_map>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPrefab, Info, All);

		// cooked Prefab のヘッダ(cook host と一致させる)。'ZPFB'。
		constexpr uint32_t kCookedMagic{ 0x5A504642u };
		constexpr uint32_t kCookedVersion{ 2 }; // v2: entity record に visible(uint8)を追加
	}

	namespace
	{
		/** cooked エンティティ列の実体化本体。rootTransform が null なら cooked のトランスフォームのまま(レベル)。 */
		PrefabSpawnResult SpawnCookedEntities(
			World& world,
			ResourceManager& resources,
			const Span<const std::byte> cooked,
			const EntityId parent,
			const WorldTransform* rootTransform);
	}

	PrefabSpawnResult SpawnPrefab(
		World& world,
		ResourceManager& resources,
		const ResPrefab& prefab,
		const EntityId parent,
		const WorldTransform& transform)
	{
		return SpawnCookedEntities(world, resources, prefab.CookedEntities(), parent, &transform);
	}

	PrefabSpawnResult SpawnLevel(World& world, ResourceManager& resources, const ResPrefab& level)
	{
		return SpawnCookedEntities(world, resources, level.CookedEntities(), EntityId{}, nullptr);
	}

	namespace
	{
	PrefabSpawnResult SpawnCookedEntities(
		World& world,
		ResourceManager& resources,
		const Span<const std::byte> cooked,
		const EntityId parent,
		const WorldTransform* rootTransform)
	{
		PrefabSpawnResult result{};

		BinaryReader reader{ std::vector<std::byte>{ cooked.begin(), cooked.end() }, 0, kCookedVersion };

		uint32_t magic{ 0 };
		uint32_t version{ 0 };
		reader(magic, version);
		if (reader.HasError() || magic != kCookedMagic || version != kCookedVersion)
		{
			ZEN_LOG(LogPrefab, Error, u8"cooked Prefab ではありません(マジック/バージョン不一致)。");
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

		// payload の id は **prefab-local**。spawn ごとの使い捨てマップで native EntityId へ写す。
		std::unordered_map<uint64_t, EntityId> localToNative{};
		localToNative.reserve(entityCount);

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
			EntityId nativeParent{ parent };
			if (parentLocalId != 0)
			{
				const auto it{ localToNative.find(parentLocalId) };
				if (it != localToNative.end())
				{
					nativeParent = it->second;
				}
			}

			const EntityId id{ world.CreateEntity(std::string{ reinterpret_cast<const char*>(name.GetData()), name.Len() }) };
			(void)world.SetParent(id, nativeParent, index);
			world.SetVisible(id, visible != 0); // 永続の可視フラグ(EditorHidden は cooked に存在しない)
			localToNative.emplace(localId, id);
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
				reader(typeName);

				const TypeInfo* type{ TypeRegistry::Get().FindByName(typeName.ToView()) };
				if (type == nullptr)
				{
					ZEN_LOG(LogPrefab, Warning,
						u8"未知のコンポーネント型です(skip): {Type}", typeName.GetData());
					// タグ付きブロブは自己記述なので、読み捨てるには型が要る。型が無い = これ以上読めない。
					ZEN_LOG(LogPrefab, Error, u8"cooked Prefab を読み進められません(未知型)。");
					return result;
				}

				EntityComponent* component{ entity->CreateComponent(type) };
				if (component == nullptr || !LoadTagged(reader, component, *type))
				{
					ZEN_LOG(LogPrefab, Error, u8"コンポーネントの読み込みに失敗しました: {Type}", typeName.GetData());
					return result;
				}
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

		// **完成**を通知する(component が全て付き、値も入った後)。描画 binding はこれで追従する
		// = Engine は Renderer を知らないままでよい。
		for (const EntityId id : result.entities)
		{
			world.NotifyEntityReady(id);
		}
		return result;
	}
	}
}
