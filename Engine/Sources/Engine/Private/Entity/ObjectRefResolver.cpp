#include <ZnEngine/Entity/ObjectRefResolver.h>

namespace zen
{
	void ObjectRefResolver::RegisterEntity(const uint64_t entityId, const EntityHandle handle)
	{
		if (entityId == 0 || handle == EntityHandle{})
		{
			return;
		}
		_entities[entityId] = handle;
		_entityIds[handle.raw] = entityId;
	}

	void ObjectRefResolver::RegisterComponent(const uint64_t componentId, const ComponentHandle handle)
	{
		if (componentId == 0 || !handle.IsValid())
		{
			return;
		}
		_components[componentId] = handle;
		const auto owner{ _entityIds.find(handle.owner.raw) };
		_componentIds[handle.serial] = SavedComponentIds{ owner != _entityIds.end() ? owner->second : 0, componentId };
	}

	uint32_t ObjectRefResolver::ResolvePending()
	{
		uint32_t unresolved{ 0 };
		for (const PendingEntityRef& pending : _pendingEntities)
		{
			const auto it{ _entities.find(pending.entityId) };
			if (it != _entities.end())
			{
				*pending.target = it->second;
			}
			else
			{
				++unresolved;
			}
		}
		for (const PendingComponentRef& pending : _pendingComponents)
		{
			const auto it{ _components.find(pending.componentId) };
			if (it != _components.end())
			{
				// 型つき(TComponentHandle<T>)も同じレイアウト。代入するのは基底の 2 メンバだけ。
				*pending.target = it->second;
			}
			else
			{
				++unresolved;
			}
		}
		_pendingEntities.clear();
		_pendingComponents.clear();
		return unresolved;
	}

	EntityHandle ObjectRefResolver::FindEntity(const uint64_t entityId) const
	{
		const auto it{ _entities.find(entityId) };
		return it != _entities.end() ? it->second : EntityHandle{};
	}

	ComponentHandle ObjectRefResolver::FindComponent(uint64_t /*entityId*/, const uint64_t componentId) const
	{
		const auto it{ _components.find(componentId) };
		return it != _components.end() ? it->second : ComponentHandle{};
	}

	uint64_t ObjectRefResolver::SaveEntityRef(const void* handle)
	{
		const EntityHandle value{ *static_cast<const EntityHandle*>(handle) };
		const auto it{ _entityIds.find(value.raw) };
		return it != _entityIds.end() ? it->second : 0;
	}

	void ObjectRefResolver::LoadEntityRef(void* handle, const uint64_t entityId)
	{
		EntityHandle* target{ static_cast<EntityHandle*>(handle) };
		*target = EntityHandle{}; // 解決できなければ無効のまま残す(前の値を引きずらない)
		if (entityId != 0)
		{
			_pendingEntities.push_back(PendingEntityRef{ target, entityId });
		}
	}

	void ObjectRefResolver::SaveComponentRef(const void* handle, uint64_t& outEntityId, uint64_t& outComponentId)
	{
		outEntityId = 0;
		outComponentId = 0;
		const ComponentHandle& value{ *static_cast<const ComponentHandle*>(handle) };
		const auto it{ _componentIds.find(value.serial) };
		if (it != _componentIds.end())
		{
			outEntityId = it->second.entityId;
			outComponentId = it->second.componentId;
		}
	}

	void ObjectRefResolver::LoadComponentRef(void* handle, const uint64_t /*entityId*/, const uint64_t componentId)
	{
		// componentId は 1 つの id 空間の中で一意(cooked も エディタも同じカウンタから採番)なので、引くのは
		// componentId だけで足りる。entityId は wire 上の診断用。
		ComponentHandle* target{ static_cast<ComponentHandle*>(handle) };
		*target = ComponentHandle{};
		if (componentId != 0)
		{
			_pendingComponents.push_back(PendingComponentRef{ target, componentId });
		}
	}
}
