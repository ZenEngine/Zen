#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPlacedAdoption, Info, All);
	}

	WorldPlacedGenerationAdoption::WorldPlacedGenerationAdoption(World& world, TickScheduler* tickScheduler, ResourceManager& resources)
		: WorldSubsystem{ world }
		, _world{ world }
		, _resources{ resources }
		, _tickScheduler{ tickScheduler }
	{
		if (_tickScheduler != nullptr)
		{
			// FrameBegin = 描画の flush(Extract)・物理の poll(Update)より前。採用した世代を両者が同じフレームの自分の同期点で拾う。
			_tick.BindLambda([this](const TickInfo&) { Poll(); });
			_tick.SetGroup(TickGroup::FrameBegin);
			_tick.SetPriority(110); // 地形の採用判断(100)の後
			_tick.SetDebugName(u8"PlacedGenerationAdoption");
			_tickScheduler->Register(_tick);
		}
	}

	WorldPlacedGenerationAdoption::~WorldPlacedGenerationAdoption() = default;

	void WorldPlacedGenerationAdoption::RegisterConsumer(IPlacedGenerationConsumer& consumer)
	{
		if (std::find(_consumers.begin(), _consumers.end(), &consumer) == _consumers.end())
		{
			_consumers.push_back(&consumer);
		}
	}

	void WorldPlacedGenerationAdoption::UnregisterConsumer(IPlacedGenerationConsumer& consumer)
	{
		std::erase(_consumers, &consumer);
	}

	void WorldPlacedGenerationAdoption::Poll()
	{
		_stats.waiting = 0;
		if (_consumers.empty())
		{
			return;
		}
		for (Entity& entity : _world.Entities())
		{
			PlacedInstancesComponent* component{ entity.FindComponentByType<PlacedInstancesComponent>() };
			if (component == nullptr)
			{
				continue;
			}
			const EntityHandle id{ entity.GetId() };
			const uint64_t raw{ static_cast<uint64_t>(id) };
			const Guid guid{ component->Placed().GetResourceId() };
			const ResPlacedInstances* current{ component->Placed().Get() };
			if (!guid.IsValid() || current == nullptr || !current->IsLoaded())
			{
				_requests.erase(raw); // 参照なし / 初回ロード中(旧世代が無い = 守るものが無い。初回の解決は描画 binder)
				continue;
			}
			const TResourcePtr<ResPlacedInstances> fresh{ _resources.TryGet<ResPlacedInstances>(ResourceId{ guid }, LoadPolicy::SelfOnly) };
			if (!fresh || fresh.Get() == current || !fresh->IsLoaded())
			{
				// 新世代はまだ無い / 既に採用済み。進行中の要求があれば捨てる(参照先の変更など)。
				if (_requests.erase(raw) != 0)
				{
					for (IPlacedGenerationConsumer* consumer : _consumers)
					{
						consumer->DiscardPlacedGeneration(id);
					}
				}
				continue;
			}
			Request& request{ _requests[raw] };
			if (request.next != fresh.Get())
			{
				// 新しい要求(連続した焼き直しは最新へ集約: 古い世代の準備は捨てる = 古い結果へ戻らない)。
				if (request.next != nullptr)
				{
					++_stats.collapsed;
					for (IPlacedGenerationConsumer* consumer : _consumers)
					{
						consumer->DiscardPlacedGeneration(id);
					}
				}
				request = Request{ .next = fresh.Get(), .generation = fresh->Generation() };
			}
			if (request.failed)
			{
				continue; // この世代は採用しない(旧配置を維持。再要求は次の世代で)
			}
			bool allReady{ true };
			for (IPlacedGenerationConsumer* consumer : _consumers)
			{
				const GenerationPrepareState state{ consumer->PreparePlacedGeneration(id, *fresh) };
				if (state == GenerationPrepareState::Failed)
				{
					request.failed = true;
					++_stats.rejected;
					ZEN_LOG(LogPlacedAdoption, Warning,
						u8"焼き込み配置の新世代の準備に失敗したので採用しません(旧配置を維持): entity={Id} generation={Gen}", raw, request.generation);
					for (IPlacedGenerationConsumer* other : _consumers)
					{
						other->DiscardPlacedGeneration(id);
					}
					allReady = false;
					break;
				}
				if (state == GenerationPrepareState::Preparing)
				{
					allReady = false; // 他の消費者の準備も進める(Prepare は冪等)
				}
			}
			if (!allReady)
			{
				if (!request.failed)
				{
					++_stats.waiting;
				}
				continue;
			}
			// 採用 = 描画・物理とも変わったセクタ一式が Ready。以後、各消費者は自分の同期点で準備済みの差分を差し替える。
			component->SetPlaced(fresh);
			++_stats.adopted;
			ZEN_LOG(LogPlacedAdoption, Info, u8"焼き込み配置の新世代を採用(描画+物理 Ready): entity={Id} generation={Gen}", raw, request.generation);
			_requests.erase(raw);
		}
	}
}
