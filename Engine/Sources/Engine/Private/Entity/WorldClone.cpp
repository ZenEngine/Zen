#include <ZnEngine/Entity/WorldClone.h>

#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/World.h>
#include <ZnFileSystem/Archive.h>            // BinaryWriter / BinaryReader
#include <ZnFileSystem/TaggedSerialization.h> // SaveTagged / LoadTagged
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <vector>

namespace zen
{
	namespace
	{
		/**
		* 複製元の参照プロパティを書き出す変換器: id = **複製元のハンドル値そのもの**(EntityHandle の raw /
		* ComponentHandle の serial)。読み込み側(ObjectRefResolver)が「複製元 → 複製先」の対応で引き直す。
		* 値は複製の間だけ存在し、保存されない。
		*/
		class SourceHandleWriter final : public ObjectRefTranslator
		{
		public:
			[[nodiscard]] uint64_t SaveEntityRef(const void* handle) override
			{
				return static_cast<const EntityHandle*>(handle)->raw;
			}
			void SaveComponentRef(const void* handle, uint64_t& outEntityId, uint64_t& outComponentId) override
			{
				const ComponentHandle& value{ *static_cast<const ComponentHandle*>(handle) };
				outEntityId = value.owner.raw;
				outComponentId = value.serial;
			}
			void LoadEntityRef(void*, uint64_t) override {}
			void LoadComponentRef(void*, uint64_t, uint64_t) override {}
		};

		void CloneEntityTree(
			const World& src, World& dst, EntityHandle srcId, EntityHandle dstParent, std::vector<EntityHandleRemap>& created,
			ObjectRefResolver& refs, std::vector<ComponentHandleRemap>* components)
		{
			const Entity* srcEntity{ src.GetEntity(srcId) };
			if (srcEntity == nullptr)
			{
				return;
			}

			const EntityHandle dstId{ dst.CreateEntity(srcEntity->GetName()) };
			if (dstParent != EntityHandle{})
			{
				(void)dst.SetParent(dstId, dstParent);
			}
			// 可視性: 永続の Visible は複製、EditorHidden(エディタの一時非表示)は複製しない
			// (PIE 世界は「編集専用非表示」を持たない=目アイコンはゲームに影響しない)。
			dst.SetVisible(dstId, srcEntity->IsVisible());
			// 安定キーは複製元と同じ(PIE の game world でもエディタのセッション id で同じ個体を指せる)。
			dst.SetStableKey(dstId, srcEntity->GetStableKeyKind(), srcEntity->GetStableKeyValue());
			created.push_back(EntityHandleRemap{ srcId, dstId });
			refs.RegisterEntity(srcId.raw, dstId);

			if (Entity* dstEntity{ dst.GetEntity(dstId) })
			{
				// コンポーネントを**個体ごとに**複製する(同型が複数あっても 1 個ずつ)。値の移送はタグ付きシリアライズ往復に委譲
				// (全 ReflectedKind / Transient 除外 / ResourceRef の refcount 安全代入 / Vector / ネスト struct)。
				// 参照プロパティ(EntityHandle / ComponentHandle)は複製元のハンドル値を id として往復させ、
				// 全エンティティの複製後に複製先のハンドルへ引き直す(参照先が後から複製されることがあるため)。
				srcEntity->ForEachComponent(
					[dstEntity, &refs, components](const EntityComponent& srcComponent)
					{
						const TypeInfo& type{ srcComponent.GetTypeInfo() };
						SourceHandleWriter sourceHandles{};
						BinaryWriter writer{};
						SaveTagged(writer, &srcComponent, type, &sourceHandles);

						EntityComponent* dstComponent{ dstEntity->CreateComponent(&type) };
						if (dstComponent != nullptr)
						{
							const Span<const std::byte> bytes{ writer.GetData() };
							BinaryReader reader{
								std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
							(void)LoadTagged(reader, dstComponent, type, &refs);
							refs.RegisterComponent(srcComponent.GetComponentHandle().serial, dstComponent->GetComponentHandle());
							if (components != nullptr)
							{
								components->push_back(ComponentHandleRemap{ srcComponent.GetComponentHandle(), dstComponent->GetComponentHandle() });
							}
						}
					});
			}

			// 子を再帰(親は dstId)。
			for (const EntityHandle childId : srcEntity->GetChildren())
			{
				CloneEntityTree(src, dst, childId, dstId, created, refs, components);
			}
		}
	}

	std::vector<EntityHandleRemap> CloneWorld(const World& src, World& dst, std::vector<ComponentHandleRemap>* outComponents)
	{
		std::vector<EntityHandleRemap> created{};
		ObjectRefResolver refs{};
		for (const EntityHandle rootId : src.Roots())
		{
			CloneEntityTree(src, dst, rootId, EntityHandle{}, created, refs, outComponents);
		}
		// 参照プロパティを複製先のハンドルへ引き直す。複製元で既に無効/失効だった参照は無効のまま残る。
		(void)refs.ResolvePending();
		// 全エンティティ完成後に Ready を配る(PrefabInstantiator と同じ = binding が全構築後に追従)。
		for (const EntityHandleRemap& remap : created)
		{
			dst.NotifyEntityReady(remap.dst);
		}
		return created;
	}
}
