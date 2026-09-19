#include <ZnEngine/Entity/WorldClone.h>

#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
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
		void CloneEntityTree(
			const World& src, World& dst, EntityHandle srcId, EntityHandle dstParent, std::vector<EntityHandleRemap>& created)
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
			created.push_back(EntityHandleRemap{ srcId, dstId });

			if (Entity* dstEntity{ dst.GetEntity(dstId) })
			{
				// コンポーネントを型ごとに複製する。値の移送はタグ付きシリアライズ往復に委譲
				// (全 ReflectedKind / Transient 除外 / ResourceRef の refcount 安全代入 / Vector / ネスト struct)。
				srcEntity->ForEachComponent(
					[dstEntity](const EntityComponent& srcComponent)
					{
						const TypeInfo& type{ srcComponent.GetTypeInfo() };
						BinaryWriter writer{};
						SaveTagged(writer, &srcComponent, type);

						EntityComponent* dstComponent{ dstEntity->CreateComponent(&type) };
						if (dstComponent != nullptr)
						{
							const Span<const std::byte> bytes{ writer.GetData() };
							BinaryReader reader{
								std::vector<std::byte>{ bytes.data(), bytes.data() + bytes.size() }, 0, 0 };
							(void)LoadTagged(reader, dstComponent, type);
						}
					});
			}

			// 子を再帰(親は dstId)。
			for (const EntityHandle childId : srcEntity->GetChildren())
			{
				CloneEntityTree(src, dst, childId, dstId, created);
			}
		}
	}

	std::vector<EntityHandleRemap> CloneWorld(const World& src, World& dst)
	{
		std::vector<EntityHandleRemap> created{};
		for (const EntityHandle rootId : src.Roots())
		{
			CloneEntityTree(src, dst, rootId, EntityHandle{}, created);
		}
		// 全エンティティ完成後に Ready を配る(PrefabInstantiator と同じ = binding が全構築後に追従)。
		for (const EntityHandleRemap& remap : created)
		{
			dst.NotifyEntityReady(remap.dst);
		}
		return created;
	}
}
