#include <ZnEngine/Entity/WorldBindingSubsystem.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <utility>

namespace zen
{
	WorldBindingSubsystem::WorldBindingSubsystem(World& world)
		: WorldSubsystem{ world }
	{
		// 観測(Ready / Added / Removing / Destroyed)と変更(ChangeSink)の購読。解除は dtor(RAII。World より先に破棄する契約)。
		GetWorld().AddObserver(*this);
		GetWorld().SubscribeChanges(*this);
	}

	WorldBindingSubsystem::~WorldBindingSubsystem()
	{
		GetWorld().UnsubscribeChanges(*this);
		GetWorld().RemoveObserver(*this);
	}

	bool WorldBindingSubsystem::UnbindComponent(const EntityHandle id, Entity& /*entity*/, EntityComponent& /*component*/)
	{
		Unbind(id);
		return true;
	}

	WorldBindingSubsystem::ChangeAction WorldBindingSubsystem::OnBoundEntityChanged(EntityHandle /*id*/, Entity& /*entity*/, const EntityChangeRecord& /*change*/)
	{
		return ChangeAction::Rebind; // 「反映されない」より「作り直す」が常に正しい(D3)。Live は層の最適化
	}

	void WorldBindingSubsystem::CollectReadyPending(std::vector<EntityHandle>& /*out*/)
	{
	}

	void WorldBindingSubsystem::OnBindRequestsProcessed()
	{
	}

	bool WorldBindingSubsystem::HasRelevantComponent(const Entity& entity) const
	{
		bool relevant{ false };
		entity.ForEachComponent([this, &relevant](const EntityComponent& component)
		{
			relevant = relevant || IsRelevant(component);
		});
		return relevant;
	}

	bool WorldBindingSubsystem::AnyRelevantChanged(const Entity& entity, const EntityChangeRecord& change) const
	{
		bool changed{ false };
		entity.ForEachComponent([this, &change, &changed](const EntityComponent& component)
		{
			changed = changed || (IsRelevant(component) && change.ComponentChanged(component.GetComponentHandle().serial));
		});
		return changed;
	}

	bool WorldBindingSubsystem::IsBound(const EntityHandle id) const noexcept
	{
		return _bound.contains(static_cast<uint64_t>(id));
	}

	void WorldBindingSubsystem::RequestBind(const EntityHandle id)
	{
		MergeRequest(id, true, nullptr);
	}

	void WorldBindingSubsystem::MergeRequest(const EntityHandle id, const bool bind, const EntityChangeRecord* changed)
	{
		const uint64_t raw{ static_cast<uint64_t>(id) };
		const auto it{ _requests.find(raw) };
		if (it == _requests.end())
		{
			BindRequest request{};
			request.bind = bind;
			request.changed.entity = id;
			if (changed != nullptr)
			{
				request.changed.Merge(*changed);
			}
			_requests.emplace(raw, request);
			_requestOrder.push_back(id);
			return;
		}
		it->second.bind = it->second.bind || bind;
		if (changed != nullptr)
		{
			it->second.changed.Merge(*changed);
		}
	}

	void WorldBindingSubsystem::EraseRequest(const EntityHandle id)
	{
		// 順序の列には残す(処理時に表に無ければ飛ばす)= 列の線形削除を避ける。
		_requests.erase(static_cast<uint64_t>(id));
	}

	void WorldBindingSubsystem::ApplyBind(const EntityHandle id, Entity& entity)
	{
		++_bindCalls;
		const BindResult result{ Bind(id, entity) };
		const uint64_t raw{ static_cast<uint64_t>(id) };
		if (result == BindResult::Bound)
		{
			_bound.insert(raw);
		}
		else
		{
			_bound.erase(raw); // Pending / NotNeeded / Failed = 結線は無い(層は Bind の中で旧結線を外している)
		}
	}

	void WorldBindingSubsystem::ProcessBindRequests()
	{
		World& world{ GetWorld() };

		// 1. 変更の表を引き取り、結線要求へ併合する。Ready でない Entity の変更は捨てる(Ready で丸ごと結線。D5)。
		//    結線済みなら「変更」(部品の列挙ごと併合)、未結線でも関係する部品を持つなら「結線」(NotNeeded だったものが
		//    部品の追加・値の変更で結線できるようになった / Removing の後に残った部品で結線し直す)。
		world.TakeChanges(*this, _changeScratch);
		for (const EntityChangeRecord& record : _changeScratch)
		{
			const Entity* entity{ world.GetEntity(record.entity) };
			if (entity == nullptr || !entity->IsReady())
			{
				continue;
			}
			if (IsBound(record.entity))
			{
				MergeRequest(record.entity, false, &record);
			}
			else if (HasRelevantComponent(*entity))
			{
				MergeRequest(record.entity, true, nullptr);
			}
			if (record.subtree)
			{
				PropagateSubtreeChange(world, *entity); // 親が動いた = 結線済みの子孫のワールド姿勢も変わる
			}
		}
		_changeScratch.clear();

		// 2. 資産待ちが解けた Entity も同じ 1 本の経路へ(再試行を別経路で Bind すると同じ同期点で二度作り直す)。
		_pendingScratch.clear();
		CollectReadyPending(_pendingScratch);
		for (const EntityHandle id : _pendingScratch)
		{
			MergeRequest(id, true, nullptr);
		}
		_pendingScratch.clear();

		// 3. 積まれた順に処理する。処理中に積まれた要求(Bind の中の書き戻しなど)は次の同期点へ。
		std::swap(_processingOrder, _requestOrder);
		_requestOrder.clear();
		std::unordered_map<uint64_t, BindRequest> requests{ std::move(_requests) };
		_requests.clear();
		for (const EntityHandle id : _processingOrder)
		{
			const auto it{ requests.find(static_cast<uint64_t>(id)) };
			if (it == requests.end())
			{
				continue; // 消された要求(Destroyed)
			}
			const BindRequest request{ it->second };
			requests.erase(it); // 同じ Entity が列に 2 回あっても 1 回だけ
			Entity* entity{ world.GetEntity(id) };
			if (entity == nullptr || !entity->IsReady())
			{
				continue; // 失効(破棄済み / Ready 前。Ready が改めて Bind 要求を積む)
			}
			if (request.bind)
			{
				ApplyBind(id, *entity); // Changed は吸収
			}
			else if (IsBound(id))
			{
				if (OnBoundEntityChanged(id, *entity, request.changed) == ChangeAction::Rebind)
				{
					ApplyBind(id, *entity);
				}
			}
		}
		_processingOrder.clear();
		OnBindRequestsProcessed();
	}

	void WorldBindingSubsystem::PropagateSubtreeChange(World& world, const Entity& entity)
	{
		for (const EntityHandle child : entity.GetChildren())
		{
			const Entity* const childEntity{ world.GetEntity(child) };
			if (childEntity == nullptr)
			{
				continue;
			}
			if (childEntity->IsReady() && IsBound(child))
			{
				// 子の部品は触られていない = Transform だけ(entityWide。AnyRelevantChanged は真になる = 姿勢の再導出を促す)。
				const EntityChangeRecord record{ EntityChangeRecord::EntityWide(child, ChangeKind::Transform, false) };
				MergeRequest(child, false, &record);
			}
			PropagateSubtreeChange(world, *childEntity);
		}
	}

	void WorldBindingSubsystem::OnEntityReady(const EntityHandle id, Entity& /*entity*/)
	{
		// 完成 = 結線要求(即時には結線しない。D4)。Attach 方式に進んだときはここが Attach の入口になる(D8)。
		MergeRequest(id, true, nullptr);
	}

	void WorldBindingSubsystem::OnComponentAdded(const EntityHandle id, Entity& entity, EntityComponent& component)
	{
		// フィールドはまだ初期値 = 同期点で読む。Ready 前の Added は捨てる(Ready で丸ごと)。
		if (entity.IsReady() && IsRelevant(component))
		{
			MergeRequest(id, true, nullptr);
		}
	}

	void WorldBindingSubsystem::OnComponentRemoving(const EntityHandle id, Entity& entity, EntityComponent& component)
	{
		if (!IsRelevant(component))
		{
			return;
		}
		// 解除は即時(寿命に縛られる)。残った部品での結線し直しは同期点で(現況から。何も無ければ NotNeeded)。
		if (UnbindComponent(id, entity, component))
		{
			_bound.erase(static_cast<uint64_t>(id));
		}
		if (entity.IsReady())
		{
			MergeRequest(id, true, nullptr);
		}
	}

	void WorldBindingSubsystem::OnEntityDestroyed(const EntityHandle id, Entity& /*entity*/)
	{
		Unbind(id); // 結線の有無に関わらず(層の pending 表からも外す。冪等)
		_bound.erase(static_cast<uint64_t>(id));
		EraseRequest(id);
	}
}
