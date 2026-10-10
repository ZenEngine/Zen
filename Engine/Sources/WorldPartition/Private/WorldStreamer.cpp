#include <ZnWorldPartition/WorldStreamer.h>

#include <ZnCore/Hal/PlatformInstant.h>

#include <algorithm>
#include <cmath>

namespace zen::wp
{
	namespace
	{
		/** 点から箱までの水平距離(中なら 0)。 */
		[[nodiscard]] float HorizontalDistance(const Vector3f& point, const Aabb& box) noexcept
		{
			const float dx{ (std::max)({ box.min.GetX() - point.GetX(), 0.0f, point.GetX() - box.max.GetX() }) };
			const float dz{ (std::max)({ box.min.GetZ() - point.GetZ(), 0.0f, point.GetZ() - box.max.GetZ() }) };
			return std::sqrt(dx * dx + dz * dz);
		}

		[[nodiscard]] bool OverlapsHorizontally(const Aabb& a, const Aabb& b) noexcept
		{
			return a.min.GetX() <= b.max.GetX() && b.min.GetX() <= a.max.GetX() && a.min.GetZ() <= b.max.GetZ() && b.min.GetZ() <= a.max.GetZ();
		}

		/** セルの判定に使う箱 = セルの四角と中身の bounds の合併(中身は中心で所属を決めるのではみ出し得る)。 */
		[[nodiscard]] Aabb CellExtent(const WorldPartitionManifest& manifest, const CellDesc& cell) noexcept
		{
			Aabb box{ CellSquare(manifest, cell.key) };
			box.Merge(cell.bounds);
			return box;
		}
	}

	void WorldStreamer::Reset(const WorldPartitionManifest* manifest, CellContentHandler* handler)
	{
		_manifest = manifest;
		_handler = handler;
		_cells.assign(manifest != nullptr ? manifest->cells.size() : 0, Cell{});
		_sources.clear();
		_stats = StreamingStats{};
		RefreshStats();
	}

	void WorldStreamer::SetSources(const Span<const StreamingSource> sources)
	{
		_sources.assign(sources.begin(), sources.end());
	}

	void WorldStreamer::ComputeTargets(const StreamingBudget& budget)
	{
		for (uint32_t index{ 0 }; index < _cells.size(); ++index)
		{
			Cell& cell{ _cells[index] };
			const CellDesc& desc{ _manifest->cells[index] };
			const GridDesc& grid{ _manifest->grids[desc.key.grid] };
			const Aabb extent{ CellExtent(*_manifest, desc) };
			const Vector3f center{ extent.Center() };
			const bool wanted{ cell.target != CellTargetState::Unloaded };
			CellTargetState target{ CellTargetState::Unloaded };
			int32_t priority{ (std::numeric_limits<int32_t>::min)() };
			float timeToReach{ (std::numeric_limits<float>::max)() };
			for (const StreamingSource& source : _sources)
			{
				const float distance{ HorizontalDistance(source.position, extent) };
				// 要っているセルは余白まで残す(境界での出入りの繰り返しを防ぐ)。
				const float range{ grid.loadingRange * source.rangeScale + (wanted ? budget.unloadMargin : 0.0f) };
				if (distance > range || source.target == CellTargetState::Unloaded)
				{
					continue;
				}
				target = (std::max)(target, source.target);
				// 到達までの時間 = 距離 ÷ セルへ近づく速さ(下限あり)。進行方向のセルが先。
				const float dx{ center.GetX() - source.position.GetX() };
				const float dz{ center.GetZ() - source.position.GetZ() };
				const float length{ std::sqrt(dx * dx + dz * dz) };
				const float closing{ length > 1.0e-3f ? (source.velocity.GetX() * dx + source.velocity.GetZ() * dz) / length : 0.0f };
				const float time{ distance / (std::max)(closing, budget.minClosingSpeed) };
				if (source.priority > priority || (source.priority == priority && time < timeToReach))
				{
					priority = source.priority;
					timeToReach = time;
				}
			}
			cell.target = target;
			cell.priority = priority;
			cell.timeToReach = timeToReach;
		}
	}

	void WorldStreamer::Advance(const StreamingBudget& budget, const bool synchronous)
	{
		// 進める順 = 優先度の高い順 → 到達までの時間の短い順(セル番号で決定的に)。
		std::vector<uint32_t> order(_cells.size());
		for (uint32_t i{ 0 }; i < order.size(); ++i)
		{
			order[i] = i;
		}
		std::stable_sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b)
		{
			if (_cells[a].priority != _cells[b].priority)
			{
				return _cells[a].priority > _cells[b].priority;
			}
			return _cells[a].timeToReach < _cells[b].timeToReach;
		});

		// 1) 外す・捨てる(要らなくなったもの)は先に。常駐量を空けてから読む。
		const PlatformInstant start{ PlatformInstant::Now() };
		const auto overTime = [&]() { return !synchronous && start.ElapsedAsSeconds() * 1000.0 > budget.timeBudgetMs; };
		for (auto it{ order.rbegin() }; it != order.rend(); ++it) // 遠い・優先度の低いものから
		{
			Cell& cell{ _cells[*it] };
			if (cell.state == CellState::Active && cell.target != CellTargetState::Activated)
			{
				if (!synchronous && _stats.deactivated > 0 && (_stats.deactivated >= budget.maxDeactivations || overTime()))
				{
					continue;
				}
				_handler->Deactivate(*it);
				cell.state = CellState::Prepared;
				++_stats.deactivated;
			}
			if (cell.target == CellTargetState::Unloaded
				&& (cell.state == CellState::Prepared || cell.state == CellState::Preparing || cell.state == CellState::Failed))
			{
				_handler->Release(*it); // 公開していないので結果を捨てるだけ
				cell.state = CellState::Unloaded;
			}
		}

		// 2) 準備: 進行中のものを進め、空きがあれば新しく始める。
		uint32_t preparing{ 0 };
		for (const Cell& cell : _cells)
		{
			preparing += cell.state == CellState::Preparing ? 1 : 0;
		}
		for (const uint32_t index : order)
		{
			Cell& cell{ _cells[index] };
			if (cell.target == CellTargetState::Unloaded)
			{
				continue;
			}
			if (cell.state == CellState::Unloaded)
			{
				if (!synchronous && preparing >= budget.maxPreparing)
				{
					continue;
				}
				cell.state = CellState::Preparing;
				++preparing;
			}
			if (cell.state == CellState::Preparing)
			{
				const CellContentHandler::PrepareStatus status{ _handler->Prepare(index, synchronous) };
				if (status == CellContentHandler::PrepareStatus::Ready)
				{
					cell.state = CellState::Prepared;
					--preparing;
				}
				else if (status == CellContentHandler::PrepareStatus::Failed)
				{
					cell.state = CellState::Failed;
					--preparing;
				}
			}
		}

		// 3) 公開(優先度の高い順・予算まで)。
		for (const uint32_t index : order)
		{
			Cell& cell{ _cells[index] };
			if (cell.state != CellState::Prepared || cell.target != CellTargetState::Activated)
			{
				continue;
			}
			if (!synchronous && _stats.activated > 0 && (_stats.activated >= budget.maxActivations || overTime()))
			{
				break;
			}
			_handler->Activate(index);
			cell.state = CellState::Active;
			++_stats.activated;
		}
	}

	void WorldStreamer::Update(const StreamingBudget& budget, const bool synchronous)
	{
		if (_manifest == nullptr || _handler == nullptr)
		{
			return;
		}
		_stats.activated = 0;
		_stats.deactivated = 0;
		ComputeTargets(budget);
		Advance(budget, synchronous);
		RefreshStats();
	}

	void WorldStreamer::Shutdown()
	{
		if (_handler != nullptr)
		{
			for (uint32_t index{ 0 }; index < _cells.size(); ++index)
			{
				Cell& cell{ _cells[index] };
				if (cell.state == CellState::Active)
				{
					_handler->Deactivate(index);
					cell.state = CellState::Prepared;
				}
				if (cell.state != CellState::Unloaded)
				{
					_handler->Release(index);
					cell.state = CellState::Unloaded;
				}
				cell.target = CellTargetState::Unloaded;
			}
		}
		_cells.clear();
		_sources.clear();
		_manifest = nullptr;
		_handler = nullptr;
		_stats = StreamingStats{};
	}

	void WorldStreamer::RefreshStats()
	{
		std::fill(std::begin(_stats.cells), std::end(_stats.cells), 0u);
		_stats.pending = 0;
		for (const Cell& cell : _cells)
		{
			++_stats.cells[static_cast<uint32_t>(cell.state)];
			const bool reached{ (cell.target == CellTargetState::Unloaded && cell.state == CellState::Unloaded)
				|| (cell.target == CellTargetState::Loaded && cell.state == CellState::Prepared)
				|| (cell.target == CellTargetState::Activated && cell.state == CellState::Active) };
			_stats.pending += (!reached && cell.state != CellState::Failed) ? 1 : 0;
		}
		_stats.blockedSources = 0;
		for (uint32_t source{ 0 }; source < _sources.size(); ++source)
		{
			_stats.blockedSources += IsSourceBlocked(source) ? 1 : 0;
		}
	}

	bool WorldStreamer::IsStreamingCompleted() const noexcept
	{
		return _stats.pending == 0 && _stats.cells[static_cast<uint32_t>(CellState::Failed)] == 0;
	}

	bool WorldStreamer::IsRegionActive(const Aabb& region, const uint32_t gridMask) const noexcept
	{
		if (_manifest == nullptr)
		{
			return true;
		}
		for (uint32_t index{ 0 }; index < _cells.size(); ++index)
		{
			const CellDesc& desc{ _manifest->cells[index] };
			if ((gridMask & (1u << (desc.key.grid & 31u))) == 0)
			{
				continue;
			}
			if (OverlapsHorizontally(CellExtent(*_manifest, desc), region) && _cells[index].state != CellState::Active)
			{
				return false;
			}
		}
		return true;
	}

	bool WorldStreamer::IsSourceBlocked(const uint32_t source) const noexcept
	{
		if (_manifest == nullptr || source >= _sources.size() || !_sources[source].blockOnSlowStreaming)
		{
			return false;
		}
		const Aabb here{ Aabb::Point(_sources[source].position) };
		for (uint32_t index{ 0 }; index < _cells.size(); ++index)
		{
			const CellDesc& desc{ _manifest->cells[index] };
			if (!_manifest->grids[desc.key.grid].blockOnSlowStreaming)
			{
				continue;
			}
			if (OverlapsHorizontally(CellExtent(*_manifest, desc), here) && _cells[index].state != CellState::Active)
			{
				return true;
			}
		}
		return false;
	}
}
