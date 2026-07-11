#pragma once
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityId.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <algorithm>
#include <concepts>
#include <memory>
#include <string>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	/**
	* World に添付できるサブシステム型 = ZEN_REFLECT_BODY(StaticTypeInfo)を持つ。
	* 型キーはリフレクションの TypeInfo(単一実体=ポインタ同一性が DLL 間で安定。
	* TSubsystemCollection と同じ規約で、名前つきのデバッグ列挙や将来の型走査にもそのまま乗る)。
	*/
	template<class T>
	concept ReflectedWorldSubsystem = requires { { T::StaticTypeInfo() } -> std::same_as<const TypeInfo&>; };

	/**
	* シーン(配置 Entity の集合)。Entity は slot_map で所有し、EntityId(安定ハンドル)で参照/削除する。
	* エンティティは<b>親子階層</b>を成す(Unity の Transform 親子相当)。階層の真実は本クラスが持ち、
	* Entity の _parent/_children を一貫して更新する。ルートは <see cref="Roots"/>。
	*
	* **サブシステム添付**: World は Engine 層の文脈として、各層のアスペクト(描画=WorldRenderAttachment 等)を
	* 型キーで所有添付できる(Engine は中身の型を知らない)。規約:
	*  - 添付/取り外しは**合成ルート(EngineLoop 等)のみ**が行う(単一書き手。散在 Set は依存を見えなくする)
	*  - サブシステム同士は destructor で互いを参照してはいけない。相互依存の破棄順が要る場合は
	*    合成ルートが明示 Detach 順を持つ(map は順序を持たない)
	*  - World 破棄時に添付が残っていたら契約違反(dtor で check)。GPU 等の下位資源より先に
	*    合成ルートが Detach すること — この契約をコメント運用に戻さないための check である
	*/
	class World
	{
	public:
		World() = default;
		~World()
		{
			// 添付の取り外し漏れ=寿命契約違反(添付物が参照する下位資源が既に死んでいる恐れ)。
			ZEN_CHECK(_subsystems.empty());
		}

		World(const World&) = delete;
		World& operator=(const World&) = delete;

		/** サブシステムを添付し所有する(型ごとに 1 個。二重添付は check)。合成ルート専用。 */
		template<ReflectedWorldSubsystem T>
		T& AttachWorldSubsystem(std::unique_ptr<T> subsystem)
		{
			ZEN_CHECK(subsystem != nullptr);
			T* raw{ subsystem.release() };
			const auto [it, inserted]{ _subsystems.emplace(&T::StaticTypeInfo(),
				ErasedSubsystem{ raw, [](void* p) noexcept { delete static_cast<T*>(p); } }) };
			ZEN_CHECK(inserted);
			return *raw;
		}

		/** 添付済みサブシステムを引く(未添付は nullptr)。「必ずある」文脈では各層の check 付きヘルパを使うこと。 */
		template<ReflectedWorldSubsystem T>
		[[nodiscard]] T* FindWorldSubsystem() const noexcept
		{
			const auto it{ _subsystems.find(&T::StaticTypeInfo()) };
			return it != _subsystems.end() ? static_cast<T*>(it->second.get()) : nullptr;
		}

		/** サブシステムを取り外して破棄する(未添付は no-op)。合成ルート専用(破棄順の明示に使う)。 */
		template<ReflectedWorldSubsystem T>
		void DetachWorldSubsystem()
		{
			_subsystems.erase(&T::StaticTypeInfo());
		}
		/** ルート(親なし)で Entity を生成し、その安定 ID を返す。 */
		EntityId CreateEntity()
		{
			const EntityId id{ _entities.emplace() };
			_roots.push_back(id);
			return id;
		}

		/** 名前付きでルート Entity を生成する。 */
		EntityId CreateEntity(std::string name)
		{
			const EntityId id{ CreateEntity() };
			if (Entity* entity{ GetEntity(id) })
			{
				entity->SetName(std::move(name));
			}
			return id;
		}

		/** Entity を破棄する(子孫ごと。親/ルートからも外す)。 */
		void DestroyEntity(EntityId id)
		{
			Entity* entity{ GetEntity(id) };
			if (entity == nullptr)
			{
				return;
			}
			DetachFromParent(id, *entity);

			const std::vector<EntityId> children{ entity->_children }; // コピーしてから再帰
			for (const EntityId child : children)
			{
				DestroyEntity(child);
			}
			_entities.erase(id);
		}

		/** child を parent(無効= ルート)の index 位置へ付け替える(index<0 で末尾)。 */
		void SetParent(EntityId child, EntityId parent, int index = -1)
		{
			Entity* childEntity{ GetEntity(child) };
			if (childEntity == nullptr || child == parent)
			{
				return;
			}
			DetachFromParent(child, *childEntity);
			childEntity->_parent = parent;
			InsertChild(SiblingList(parent), child, index);
		}

		[[nodiscard]] Entity* GetEntity(EntityId id) { return _entities.get(id); }
		[[nodiscard]] const Entity* GetEntity(EntityId id) const { return _entities.get(id); }

		/** トップレベル(親なし)エンティティ。 */
		[[nodiscard]] const std::vector<EntityId>& Roots() const noexcept { return _roots; }

		[[nodiscard]] EntityRegistry& Entities() { return _entities; }
		[[nodiscard]] const EntityRegistry& Entities() const { return _entities; }

	private:
		// 親(無効なら _roots)の子リスト。
		std::vector<EntityId>& SiblingList(EntityId parent)
		{
			if (!(parent == EntityId{}))
			{
				if (Entity* parentEntity{ GetEntity(parent) })
				{
					return parentEntity->_children;
				}
			}
			return _roots;
		}

		void DetachFromParent(EntityId id, Entity& entity)
		{
			std::vector<EntityId>& siblings{ SiblingList(entity._parent) };
			std::erase(siblings, id);
			entity._parent = EntityId{};
		}

		static void InsertChild(std::vector<EntityId>& siblings, EntityId id, int index)
		{
			if (index < 0 || static_cast<size_t>(index) >= siblings.size())
			{
				siblings.push_back(id);
			}
			else
			{
				siblings.insert(siblings.begin() + index, id);
			}
		}

		EntityRegistry _entities{};
		std::vector<EntityId> _roots{};
		// 型キー(TypeInfo=単一実体)→ 所有サブシステム(型消去)。順序を持たない=破棄順が要る添付は
		// 合成ルートが明示 Detach。
		using ErasedSubsystem = std::unique_ptr<void, void (*)(void*) noexcept>;
		std::unordered_map<const TypeInfo*, ErasedSubsystem> _subsystems{};
	};
}
