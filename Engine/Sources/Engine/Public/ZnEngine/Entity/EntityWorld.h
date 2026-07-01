#pragma once
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityId.h>

#include <algorithm>
#include <string>
#include <utility>
#include <vector>

namespace zen
{
	/**
	* シーン(配置 Entity の集合)。Entity は slot_map で所有し、EntityId(安定ハンドル)で参照/削除する。
	* エンティティは<b>親子階層</b>を成す(Unity の Transform 親子相当)。階層の真実は本クラスが持ち、
	* Entity の _parent/_children を一貫して更新する。ルートは <see cref="Roots"/>。
	*/
	class EntityWorld
	{
	public:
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
	};
}
