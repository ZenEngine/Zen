#include <ZnRenderIntegration/ComponentRenderBinderRegistry.h>
#include <ZnCore/Reflection/TypeInfo.h>

namespace zen
{
	IComponentRenderBinder::~IComponentRenderBinder() = default;

	void IComponentRenderBinder::CollectAffectedEntities(const RenderAssetChange&, std::vector<uint64_t>&)
	{
	}

	void IComponentRenderBinder::CollectAffectedByEntityChanges(Span<const uint64_t>, Span<const uint64_t>, std::vector<uint64_t>&)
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

	RenderObjectId RenderObjectIdAllocator::Allocate()
	{
		uint32_t index{ 0 };
		if (!_free.empty())
		{
			index = _free.back();
			_free.pop_back();
		}
		else
		{
			index = static_cast<uint32_t>(_generations.size());
			_generations.push_back(0);
		}
		++_generations[index]; // 再利用でも新規でも世代を進める(0 は無効なので初回は 1)
		++_live;
		return RenderObjectId{ index, _generations[index] };
	}

	void RenderObjectIdAllocator::Release(const RenderObjectId id)
	{
		if (!id.IsValid() || id.index >= _generations.size() || _generations[id.index] != id.generation)
		{
			return; // 未割当 / 旧世代の二重解放
		}
		_releasedThisSync.push_back(id.index);
		--_live;
		// generation はここでは進めない(次の Allocate が進める)。Allocate は CommitSyncPoint 後にしか
		// この index を返さないので、同一 packet 内で Remove と同 index の Upsert は並ばない。
	}

	void RenderObjectIdAllocator::CommitSyncPoint()
	{
		_free.insert(_free.end(), _releasedThisSync.begin(), _releasedThisSync.end());
		_releasedThisSync.clear();
	}

	void RenderObjectIdAllocator::Clear()
	{
		_free.clear();
		_releasedThisSync.clear();
		for (uint32_t index{ 0 }; index < _generations.size(); ++index)
		{
			if (_generations[index] != 0)
			{
				_free.push_back(index); // 世代は据え置き(次の Allocate で +1 = 古い packet と一致しない)
			}
		}
		_live = 0;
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
