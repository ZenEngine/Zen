#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	IComponentRenderBinder::~IComponentRenderBinder() = default;

	void IComponentRenderBinder::CollectAffectedEntities(const RenderAssetChange&, std::vector<uint64_t>&)
	{
	}

	void IComponentRenderBinder::BeginFrame(const RenderFrameContext&)
	{
	}

	void IComponentRenderBinder::ClearSelection()
	{
	}

	void IComponentRenderBinder::SetSelected(ComponentHandle, bool)
	{
	}

	uint32_t PickingIdTable::Allocate(const uint64_t entityRaw)
	{
		const uint32_t id{ _next++ };
		_entities.emplace(id, entityRaw);
		return id;
	}

	void PickingIdTable::Free(const uint32_t pickingId)
	{
		if (pickingId != 0)
		{
			_entities.erase(pickingId);
		}
	}

	uint64_t PickingIdTable::Resolve(const uint32_t pickingId) const
	{
		if (pickingId == 0)
		{
			return 0; // 0 = 何もない(ID ターゲットのクリア値)
		}
		const auto it{ _entities.find(pickingId) };
		return it != _entities.end() ? it->second : 0;
	}

	void PickingIdTable::Clear()
	{
		_entities.clear(); // 採番カウンタは進めたまま(ID 再利用による誤ピックを避ける)
	}

	ComponentRenderBinderRegistry& ComponentRenderBinderRegistry::Get() noexcept
	{
		static ComponentRenderBinderRegistry instance{};
		return instance;
	}

	void ComponentRenderBinderRegistry::Register(const TypeInfo& type, const ComponentRenderBinderFactory factory)
	{
		for (ComponentRenderBinderRegistration& registration : _registrations)
		{
			if (registration.type == &type)
			{
				registration.factory = factory; // 同一型は上書き(冪等)
				++_generation;
				return;
			}
		}
		_registrations.push_back(ComponentRenderBinderRegistration{ &type, factory });
		++_generation;
	}

	void ComponentRenderBinderRegistry::Clear()
	{
		_registrations.clear();
		++_generation;
	}

	int32_t ComponentRenderBinderRegistry::FindIndex(const TypeInfo& type) const noexcept
	{
		// 完全一致優先、次に基底チェーンを近い順に辿る(派生型の専用 binder が基底の汎用 binder に勝つ)。
		for (const TypeInfo* current{ &type }; current != nullptr; current = current->GetSuper())
		{
			for (size_t i{ 0 }; i < _registrations.size(); ++i)
			{
				if (_registrations[i].type == current)
				{
					return static_cast<int32_t>(i);
				}
			}
		}
		return -1;
	}
}
