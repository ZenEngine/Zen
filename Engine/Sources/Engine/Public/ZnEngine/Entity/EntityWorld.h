#pragma once
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityId.h>

namespace zen
{
	/**
	* シーン(配置 Entity の集合)。Entity は slot_map で所有し、EntityId(安定ハンドル)で
	* 参照/削除する(エディタ同期にも使える)。当面フラット。将来 WorldAsset ロード/階層へ拡張。
	*/
	class EntityWorld
	{
	public:
		/** Entity を生成し、その安定 ID を返す。 */
		EntityId CreateEntity() { return _entities.emplace(); }

		void DestroyEntity(EntityId id) { _entities.erase(id); }

		[[nodiscard]] Entity* GetEntity(EntityId id) { return _entities.get(id); }
		[[nodiscard]] const Entity* GetEntity(EntityId id) const { return _entities.get(id); }

		[[nodiscard]] EntityRegistry& Entities() { return _entities; }
		[[nodiscard]] const EntityRegistry& Entities() const { return _entities; }

	private:
		EntityRegistry _entities{};
	};
}
