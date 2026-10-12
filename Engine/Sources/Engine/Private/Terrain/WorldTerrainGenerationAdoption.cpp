#include <ZnEngine/Terrain/WorldTerrainGenerationAdoption.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainAdoption, Info, All);
	}

	WorldTerrainGenerationAdoption::WorldTerrainGenerationAdoption(World& world, TickScheduler* tickScheduler, ResourceManager& resources)
		: WorldSubsystem{ world }
		, _world{ world }
		, _resources{ resources }
		, _tickScheduler{ tickScheduler }
	{
		if (_tickScheduler != nullptr)
		{
			// FrameBegin = 描画の flush(Extract)・物理の poll(Update)より前。採用した世代を両者が同じフレームの
			// 自分の同期点で拾う(描画 = FlushChangedEntities / 物理 = ValidateTerrainResources)。
			_tick.BindLambda([this](const TickInfo&) { Poll(); });
			_tick.SetGroup(TickGroup::FrameBegin);
			_tick.SetPriority(100); // 入力の取り込み(既定 0)の後
			_tick.SetDebugName(u8"TerrainGenerationAdoption");
			_tickScheduler->Register(_tick);
		}
	}

	WorldTerrainGenerationAdoption::~WorldTerrainGenerationAdoption() = default;

	void WorldTerrainGenerationAdoption::RegisterConsumer(ITerrainGenerationConsumer& consumer)
	{
		if (std::find(_consumers.begin(), _consumers.end(), &consumer) == _consumers.end())
		{
			_consumers.push_back(&consumer);
		}
	}

	void WorldTerrainGenerationAdoption::UnregisterConsumer(ITerrainGenerationConsumer& consumer)
	{
		std::erase(_consumers, &consumer);
	}

	void WorldTerrainGenerationAdoption::Poll()
	{
		_stats.waiting = 0;
		if (_consumers.empty())
		{
			return; // 消費者が居ない World(プレビュー等)= 採用判断は無い(binder が従来どおり自分で切り替える)
		}
		// 型索引で TerrainComponent だけを回す(Entity 数に依存しない。Docs/Design/WorldTypeIndex.md §6)。
		// 要求(_requests = entity raw キー)と消費者の準備(Prepare / Discard / CanAdopt)は Entity 単位なので、同じ Entity に
		// 同型が複数あっても owner の最初の個体(= FindComponentByType と同じ個体)だけを扱う(DisallowMultiple は
		// Entity::AddComponent では検査されないので頼らない)。ループ内で AddComponent / Destroy* / CreateEntity は呼ばない
		// (SetTerrain はコンポーネントの値の書き込みで、構造変更ではない)。
		for (TerrainComponent* component : _world.ComponentsOf<TerrainComponent>())
		{
			const EntityHandle id{ component->GetOwner() };
			Entity* const owner{ _world.GetEntity(id) };
			if (owner == nullptr || component != owner->FindComponentByType<TerrainComponent>())
			{
				continue; // 同じ Entity の 2 個目以降
			}
			const uint64_t raw{ static_cast<uint64_t>(id) };
			const Guid guid{ component->Terrain().GetResourceId() };
			const ResTerrain* current{ component->Terrain().Get() };
			if (!guid.IsValid() || current == nullptr || !current->IsLoaded())
			{
				// 参照なし / 初回ロード中(旧世代が無い = 守るものが無い。初回の解決は描画 binder が行う)。
				_requests.erase(raw);
				continue;
			}
			const TResourcePtr<ResTerrain> fresh{ _resources.TryGet<ResTerrain>(ResourceId{ guid }, LoadPolicy::SelfOnly) };
			if (!fresh || fresh.Get() == current || !fresh->IsLoaded())
			{
				// 新世代はまだ無い / 既に採用済み。進行中の要求があれば(参照先が変わった等)捨てる。
				if (const auto it{ _requests.find(raw) }; it != _requests.end())
				{
					for (ITerrainGenerationConsumer* consumer : _consumers)
					{
						consumer->DiscardTerrainGeneration(id);
					}
					_requests.erase(it);
				}
				continue;
			}

			Request& request{ _requests[raw] };
			if (request.next != fresh.Get())
			{
				// 新しい要求(連続 reload は最新に集約 §2.4: 古い準備は捨てる)。
				if (request.next != nullptr)
				{
					ZEN_LOG(LogTerrainAdoption, Info, u8"地形の世代要求を最新へ集約: entity={Id} {Old} → {New}",
						raw, request.generation, fresh->Generation());
					for (ITerrainGenerationConsumer* consumer : _consumers)
					{
						consumer->DiscardTerrainGeneration(id);
					}
				}
				request = Request{ .next = fresh.Get(), .generation = fresh->Generation() };
			}
			if (request.failed)
			{
				continue; // この世代は採用しない(再要求は次の世代で)
			}

			bool allReady{ true };
			for (ITerrainGenerationConsumer* consumer : _consumers)
			{
				const TerrainGenerationPrepareState state{ consumer->PrepareTerrainGeneration(id, *fresh) };
				if (state == TerrainGenerationPrepareState::Failed)
				{
					request.failed = true;
					++_stats.rejected;
					ZEN_LOG(LogTerrainAdoption, Warning,
						u8"地形の新世代の準備に失敗したので採用しません(旧世代を維持): entity={Id} generation={Gen}", raw, request.generation);
					for (ITerrainGenerationConsumer* other : _consumers)
					{
						other->DiscardTerrainGeneration(id);
					}
					allReady = false;
					break;
				}
				if (state == TerrainGenerationPrepareState::Preparing)
				{
					allReady = false;
				}
			}
			if (!allReady)
			{
				if (!request.failed) { ++_stats.waiting; }
				continue;
			}
			bool canAdopt{ true };
			for (ITerrainGenerationConsumer* consumer : _consumers)
			{
				if (!consumer->CanAdoptTerrainGeneration(id))
				{
					canAdopt = false;
					break;
				}
			}
			if (!canAdopt)
			{
				++_stats.waiting;
				if (!request.waitLogged)
				{
					request.waitLogged = true;
					ZEN_LOG(LogTerrainAdoption, Info, u8"地形の新世代は準備済み。編集の確定を待って採用します: entity={Id} generation={Gen}",
						raw, request.generation);
				}
				continue;
			}
			// 採用 = 描画・物理とも Ready。以後、各消費者は自分の同期点で新世代へ切り替える。
			component->SetTerrain(fresh);
			++_stats.adopted;
			ZEN_LOG(LogTerrainAdoption, Info, u8"地形の新世代を採用(描画+物理 Ready): entity={Id} generation={Gen}", raw, request.generation);
			_requests.erase(raw);
		}
	}
}
