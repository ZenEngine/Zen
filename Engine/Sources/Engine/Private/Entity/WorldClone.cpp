#include <ZnEngine/Entity/WorldClone.h>

#include <ZnEngine/Entity/ComponentValues.h> // 値を読む / 書く唯一の入口(SceneSync・cooked と同じ形式)
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Entity/ObjectRefResolver.h>
#include <ZnEngine/Entity/World.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/ObjectRefTranslator.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstddef>
#include <vector>

namespace zen
{
	namespace
	{
		/**
		* 複製元の参照プロパティを書き出す変換器: id = **複製元のハンドル値そのもの**(EntityHandle の raw /
		* ComponentHandle の serial)。読み込み側(ObjectRefResolver)が「複製元 → 複製先」の対応で引く。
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

		/** 作った部品と、後で読む値(参照先を全部作ってから読む)。 */
		struct PendingValues final
		{
			ComponentHandle component{};
			std::vector<std::byte> document{};
			bool translateRefs{ true };
		};

		void CloneEntityTree(
			const World& src, World& dst, EntityHandle srcId, EntityHandle dstParent, std::vector<EntityHandleRemap>& created,
			ObjectRefResolver& refs, std::vector<PendingValues>& values, std::vector<ComponentHandleRemap>* components)
		{
			const Entity* srcEntity{ src.GetEntity(srcId) };
			if (srcEntity == nullptr)
			{
				return;
			}

			// Entity を作る入口は World::CreateEntity 1 つ(SceneSync・cooked の実体化と同じ)。
			EntitySpawnDesc spawn{};
			spawn.name = srcEntity->GetName();
			spawn.parent = dstParent; // 子は親の末尾へ(複製元の並び順で再帰するので順序は保たれる)
			// 可視性: 永続の Visible は複製、EditorHidden(エディタの一時非表示)は複製しない
			// (PIE 世界は「編集専用非表示」を持たない=目アイコンはゲームに影響しない)。
			spawn.visible = srcEntity->IsVisible();
			// 安定キーは複製元と同じ(PIE の game world でもエディタのセッション id で同じ個体を指せる)。
			spawn.hasStableKey = true;
			spawn.stableKeyKind = srcEntity->GetStableKeyKind();
			spawn.stableKey = srcEntity->GetStableKeyValue();
			const EntityHandle dstId{ dst.CreateEntity(spawn) };
			created.push_back(EntityHandleRemap{ srcId, dstId });
			refs.RegisterEntity(srcId.raw, dstId);

			if (Entity* dstEntity{ dst.GetEntity(dstId) })
			{
				// 部品を**個体ごとに**作る(同型が複数あっても 1 個ずつ)。値は同じ形式(ZTFS)で書いて、全個体を作った後で読む
				// (参照先が後から複製されることがあるため)。参照は複製元のハンドル値を id として運ぶ。
				srcEntity->ForEachComponent(
					[dstEntity, &refs, &values, components](const EntityComponent& srcComponent)
					{
						const ComponentClass componentClass{ ComponentClassOf(srcComponent) };
						EntityComponent* dstComponent{ dstEntity->CreateComponent(componentClass) };
						if (dstComponent == nullptr)
						{
							return;
						}
						SourceHandleWriter sourceHandles{};
						// スクリプトの値は複製元の実行時ハンドルのまま運ぶ(managed のインスタンスは ScriptHost::EnterPlay が
						// remap で移送する = ここで書き換えると二重に写る)。
						values.push_back(PendingValues{ dstComponent->GetComponentHandle(),
							WriteComponentValues(&srcComponent, srcComponent.GetTypeInfo(), &sourceHandles), !componentClass.IsScript() });
						refs.RegisterComponent(srcComponent.GetComponentHandle().serial, dstComponent->GetComponentHandle());
						if (components != nullptr)
						{
							components->push_back(ComponentHandleRemap{ srcComponent.GetComponentHandle(), dstComponent->GetComponentHandle() });
						}
					});
			}

			// 子を再帰(親は dstId)。
			for (const EntityHandle childId : srcEntity->GetChildren())
			{
				CloneEntityTree(src, dst, childId, dstId, created, refs, values, components);
			}
		}
	}

	std::vector<EntityHandleRemap> CloneWorld(const World& src, World& dst, std::vector<ComponentHandleRemap>* outComponents)
	{
		std::vector<EntityHandleRemap> created{};
		std::vector<PendingValues> values{};
		ObjectRefResolver refs{};
		for (const EntityHandle rootId : src.Roots())
		{
			CloneEntityTree(src, dst, rootId, EntityHandle{}, created, refs, values, outComponents);
		}
		// 値を読む(参照先は全部居る)。複製元で既に無効 / 失効だった参照は無効のまま残る。資産は複製元で解決済み = ルート要求しない。
		for (const PendingValues& pending : values)
		{
			if (EntityComponent* const component{ pending.component.Resolve(dst) })
			{
				const ComponentValueSource source{ pending.translateRefs ? &refs : nullptr, nullptr };
				(void)ReadComponentValues(component, component->GetTypeInfo(),
					Span<const std::byte>{ pending.document.data(), pending.document.size() }, source);
			}
		}
		// 全エンティティ完成後に Ready を配る(PrefabInstantiator と同じ = binding が全構築後に追従)。
		for (const EntityHandleRemap& remap : created)
		{
			dst.NotifyEntityReady(remap.dst);
		}
		return created;
	}
}
