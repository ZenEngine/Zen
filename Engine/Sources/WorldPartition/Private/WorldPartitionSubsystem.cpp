#include <ZnWorldPartition/WorldPartitionSubsystem.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Modules/ModuleManager.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/PrefabInstantiator.h>
#include <ZnEngine/Entity/World.h>

#include <algorithm>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldPartitionSubsystem)
	ZEN_END_REFLECT(WorldPartitionSubsystem)

	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogWorldPartition, Info, All);

		CVarInt GCVarStreamingSynchronous(u8"wp.Streaming.Synchronous", 0,
			u8"1 = World Partition の Update が毎回、目標まで同期で全部進める(準備も待つ。切り分け・決定的な再現用)");
	}

	/** WorldStreamer の受け手: セルの中身(エンティティの塊・静的ジオメトリ)を World と受け手の表へ出し入れする。 */
	class WorldPartitionSubsystem::Handler final : public wp::CellContentHandler
	{
	public:
		explicit Handler(WorldPartitionSubsystem& owner) noexcept : _owner{ owner } {}

		[[nodiscard]] PrepareStatus Prepare(const uint32_t cell, const bool synchronous) override
		{
			// 1) セルの依存資産を読む(§15。ImportMap では Streaming = レベルと一緒には読まれない)。読み込みは ResourceManager の
			//    ローダ(DirectStorage の有無に依らない)。要求のピンが根を、読み終えた時点の借り(lease)が閉包を守る。
			// 2) 静的ジオメトリ: 受け手が資産を使えるようになるまで待つ(公開は失敗しない)。
			const wp::CellDesc& desc{ _owner._manifest->cells[cell] };
			WorldPartitionSubsystem::CellAssets& assets{ _owner._cellAssets[cell] };
			if (!desc.dependencies.empty() && _owner._resources != nullptr && !assets.counted)
			{
				if (assets.request == nullptr)
				{
					std::vector<ResourceId> ids{};
					ids.reserve(desc.dependencies.size());
					for (const Guid& id : desc.dependencies)
					{
						ids.push_back(ResourceId{ id });
					}
					assets.request = _owner._resources->Load(Span<const ResourceId>{ ids.data(), ids.size() });
				}
				if (synchronous)
				{
					assets.request->Wait();
				}
				if (!assets.request->IsComplete())
				{
					return PrepareStatus::Pending;
				}
				if (assets.request->HasFailures())
				{
					++_owner._failedAssetLoads; // セルは出す(欠けた資産は既定値で描く = 通常のレベルと同じ)。数えて警告する
					ZEN_LOG(LogWorldPartition, Warning, u8"セル ({}, {}, {}) の依存資産の一部を読めない", desc.key.grid, desc.key.x, desc.key.z);
				}
				// 借りる: 依存 + ロード済みの Hard 閉包(マテリアル → テクスチャ)。
				for (const Guid& id : desc.dependencies)
				{
					if (std::find(assets.leased.begin(), assets.leased.end(), id) == assets.leased.end())
					{
						assets.leased.push_back(id);
					}
					_owner._resources->CollectHardClosure(id, assets.leased);
				}
				std::sort(assets.leased.begin(), assets.leased.end(), [](const Guid& a, const Guid& b)
					{ return a.high != b.high ? a.high < b.high : a.low < b.low; });
				assets.leased.erase(std::unique(assets.leased.begin(), assets.leased.end()), assets.leased.end());
				for (const Guid& id : assets.leased)
				{
					++_owner._leases[id];
				}
				assets.counted = true;
			}
			bool ready{ true };
			if (!desc.staticGeometry.Empty())
			{
				for (IStaticGeometrySink* sink : _owner._sinks)
				{
					ready = sink->PrepareCell(cell, desc.staticGeometry) && ready;
				}
			}
			return ready ? PrepareStatus::Ready : PrepareStatus::Pending;
		}

		void Activate(const uint32_t cell) override
		{
			const wp::CellDesc& desc{ _owner._manifest->cells[cell] };
			std::vector<EntityHandle>& entities{ _owner._cellEntities[cell] };
			if (!desc.entityChunk.empty() && _owner._resources == nullptr)
			{
				ZEN_LOG(LogWorldPartition, Error, u8"セル ({}, {}, {}) のエンティティを出せない(ResourceManager が未設定)",
					desc.key.grid, desc.key.x, desc.key.z);
			}
			else if (!desc.entityChunk.empty())
			{
				const PrefabSpawnResult spawned{ SpawnLevelChunk(_owner.GetWorld(), *_owner._resources,
					Span<const std::byte>{ desc.entityChunk.data(), desc.entityChunk.size() }) };
				// 外すときはルートだけ壊せば子も消える(親 → 子の順で並んでいる)。
				for (const EntityHandle id : spawned.entities)
				{
					const Entity* entity{ _owner.GetWorld().GetEntity(id) };
					if (entity != nullptr && entity->GetParent() == EntityHandle{})
					{
						entities.push_back(id);
					}
				}
			}
			if (!desc.staticGeometry.Empty())
			{
				if (_owner._sinks.empty())
				{
					++_owner._staticWithoutSink; // 黙って描かないことはしない: 数えて警告する
					ZEN_LOG(LogWorldPartition, Warning, u8"セル ({}, {}, {}) の静的ジオメトリ {} 個を受ける受け手が無い(描画も衝突も出ない)",
						desc.key.grid, desc.key.x, desc.key.z, desc.staticGeometry.instances.size());
				}
				for (IStaticGeometrySink* sink : _owner._sinks)
				{
					sink->AddCell(cell, desc.staticGeometry);
				}
			}
		}

		void Deactivate(const uint32_t cell) override
		{
			const wp::CellDesc& desc{ _owner._manifest->cells[cell] };
			if (!desc.staticGeometry.Empty())
			{
				for (IStaticGeometrySink* sink : _owner._sinks)
				{
					sink->RemoveCell(cell);
				}
			}
			std::vector<EntityHandle>& entities{ _owner._cellEntities[cell] };
			for (const EntityHandle id : entities)
			{
				_owner.GetWorld().DestroyEntity(id); // 遅延(World の同期点で外れる。子も一緒)
			}
			entities.clear();
		}

		void Release(const uint32_t cell) override
		{
			if (!_owner._manifest->cells[cell].staticGeometry.Empty())
			{
				for (IStaticGeometrySink* sink : _owner._sinks)
				{
					sink->ReleaseCell(cell);
				}
			}
			// 借りを返す。借り手が 0 になった資産は、待ってから外す候補にする(Entity の破棄と描画の記録が参照を手放してから)。
			WorldPartitionSubsystem::CellAssets& assets{ _owner._cellAssets[cell] };
			for (const Guid& id : assets.leased)
			{
				const auto lease{ _owner._leases.find(id) };
				if (lease != _owner._leases.end() && --lease->second == 0)
				{
					_owner._leases.erase(lease);
					_owner._pendingUnloads.push_back(PendingUnload{ id, _owner._updateCount + _owner._unloadDelayUpdates });
				}
			}
			assets = WorldPartitionSubsystem::CellAssets{}; // 要求のピンも返す
		}

	private:
		WorldPartitionSubsystem& _owner;
	};

	WorldPartitionSubsystem::WorldPartitionSubsystem(World& world, TickScheduler* tickScheduler)
		: WorldSubsystem{ world }
	{
		if (tickScheduler != nullptr)
		{
			// フレームの先頭(ゲームの Update より前)で出し入れする = そのフレームのゲームと描画は同じセルの集合を見る。
			_tick.BindLambda([this](const TickInfo& info) { Tick(info.deltaSeconds); });
			_tick.SetGroup(TickGroup::FrameBegin);
			_tick.SetPriority(500);
			_tick.SetDebugName(u8"WorldPartitionStreaming");
			tickScheduler->Register(_tick);
		}
	}

	WorldPartitionSubsystem::~WorldPartitionSubsystem() = default;

	void WorldPartitionSubsystem::Deinitialize()
	{
		Unload(); // 終了も通常の順(Deactivate → Release)
		WorldSubsystem::Deinitialize();
	}

	bool WorldPartitionSubsystem::Load(WorldPartitionManifest manifest)
	{
		Unload();
		String error{};
		if (!manifest.ValidateGrids(&error))
		{
			ZEN_LOG(LogWorldPartition, Error, u8"World Partition の目録を採用できない: {}", error);
			return false;
		}
		_manifest = std::make_unique<WorldPartitionManifest>(std::move(manifest));
		_handler = std::make_unique<Handler>(*this);
		_cellEntities.assign(_manifest->cells.size(), {});
		_cellAssets.assign(_manifest->cells.size(), {});
		_staticWithoutSink = 0;
		_streamer.Reset(_manifest.get(), _handler.get());
		ZEN_LOG(LogWorldPartition, Info, u8"World Partition: 格子 {}・セル {}", _manifest->grids.size(), _manifest->cells.size());
		return true;
	}

	void WorldPartitionSubsystem::Unload()
	{
		if (_manifest == nullptr)
		{
			return;
		}
		_streamer.Shutdown();
		_cellEntities.clear();
		_cellAssets.clear();
		// 目録を捨てる = セルの借りは全部返った。外す候補はこの場で評価する(World の終了でも描画の結線より先 = 通知が届く)。
		ProcessPendingUnloads(/*force*/ true);
		_leases.clear();
		_handler.reset();
		_manifest.reset();
	}

	void WorldPartitionSubsystem::SetSources(const Span<const StreamingSource> sources)
	{
		_gameSources.assign(sources.begin(), sources.end());
		_streamer.SetSources(sources);
	}

	void WorldPartitionSubsystem::Tick(const float deltaSeconds)
	{
		if (_manifest == nullptr)
		{
			return;
		}
		if (_gameSources.empty())
		{
			Vector3f position{ 0.0f, 0.0f, 0.0f };
			if (_viewSource && _viewSource(position))
			{
				StreamingSource source{};
				source.position = position;
				if (_hasLastViewPosition && deltaSeconds > 1.0e-4f)
				{
					source.velocity = (position - _lastViewPosition) * (1.0f / deltaSeconds);
				}
				_lastViewPosition = position;
				_hasLastViewPosition = true;
				_streamer.SetSources({ &source, 1 });
			}
			else
			{
				_streamer.SetSources({});
			}
		}
		Update();
	}

	void WorldPartitionSubsystem::Update()
	{
		if (_manifest == nullptr)
		{
			return;
		}
		_streamer.Update(_budget, GCVarStreamingSynchronous.Get() != 0);
		++_updateCount;
		ProcessPendingUnloads(/*force*/ false);
	}

	void WorldPartitionSubsystem::FlushPendingUnloads()
	{
		ProcessPendingUnloads(/*force*/ true);
	}

	void WorldPartitionSubsystem::ProcessPendingUnloads(const bool force)
	{
		if (_pendingUnloads.empty() || _resources == nullptr)
		{
			if (_resources == nullptr)
			{
				_pendingUnloads.clear();
			}
			return;
		}
		std::vector<Guid> candidates{};
		for (size_t index{ 0 }; index < _pendingUnloads.size();)
		{
			const PendingUnload& pending{ _pendingUnloads[index] };
			if (!force && pending.readyAt > _updateCount)
			{
				++index;
				continue;
			}
			// 待つ間に別のセルが借り直したものは外さない。
			if (!_leases.contains(pending.id))
			{
				candidates.push_back(pending.id);
			}
			_pendingUnloads[index] = _pendingUnloads.back();
			_pendingUnloads.pop_back();
		}
		if (candidates.empty())
		{
			return;
		}
		// 参照が残る・依存元が残る(常時常駐の資産が使う)ものは ResourceManager が外さない。
		const std::vector<ResourceManager::UnloadedEntry> unloaded{ _resources->UnloadUnreferenced(
			Span<const Guid>{ candidates.data(), candidates.size() }) };
		_unloadedTotal += unloaded.size();
		if (!unloaded.empty())
		{
			ZEN_LOG(LogWorldPartition, Debug, u8"World Partition: 使われていない資産を {} 個外した(候補 {})", unloaded.size(), candidates.size());
		}
	}

	WorldPartitionSubsystem::AssetStats WorldPartitionSubsystem::GetAssetStats() const noexcept
	{
		AssetStats stats{};
		stats.leasedAssets = static_cast<uint32_t>(_leases.size());
		stats.pendingUnloads = static_cast<uint32_t>(_pendingUnloads.size());
		stats.unloadedTotal = _unloadedTotal;
		stats.failedLoads = _failedAssetLoads;
		return stats;
	}

	void WorldPartitionSubsystem::FlushStreaming()
	{
		if (_manifest == nullptr)
		{
			return;
		}
		_streamer.Update(_budget, /*synchronous*/ true);
	}

	bool WorldPartitionSubsystem::RegisterStaticGeometrySink(IStaticGeometrySink* sink)
	{
		if (sink == nullptr || std::find(_sinks.begin(), _sinks.end(), sink) != _sinks.end())
		{
			return sink != nullptr;
		}
		if (_manifest != nullptr)
		{
			ZEN_LOG(LogWorldPartition, Error, u8"静的ジオメトリの受け手 [{}] は目録の採用前に登録する(採用中は足せない)", sink->SinkName());
			return false;
		}
		_sinks.push_back(sink);
		return true;
	}

	void WorldPartitionSubsystem::UnregisterStaticGeometrySink(IStaticGeometrySink* sink)
	{
		const auto found{ std::find(_sinks.begin(), _sinks.end(), sink) };
		if (found == _sinks.end())
		{
			return;
		}
		if (_manifest != nullptr)
		{
			for (uint32_t cell{ 0 }; cell < _manifest->cells.size(); ++cell)
			{
				if (_manifest->cells[cell].staticGeometry.Empty())
				{
					continue;
				}
				const CellState state{ _streamer.GetState(cell) };
				if (state == CellState::Active)
				{
					sink->RemoveCell(cell);
				}
				if (state != CellState::Unloaded)
				{
					sink->ReleaseCell(cell);
				}
			}
		}
		_sinks.erase(found);
	}

	const std::vector<EntityHandle>& WorldPartitionSubsystem::GetCellEntities(const uint32_t cell) const
	{
		static const std::vector<EntityHandle> empty{};
		return cell < _cellEntities.size() ? _cellEntities[cell] : empty;
	}
}

// この TU の静的登録子(型キー・コンソール)を消させないリンクアンカー(WorldPartitionModule.cpp が ZEN_PULL_TU で参照)。
ZEN_STATIC_REGISTRATION_TU(WorldPartitionSubsystem)
