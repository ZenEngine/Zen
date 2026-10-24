#include <ZnRenderer/MeshStreamingPolicy.h>
#include <algorithm>

namespace zen
{
	MeshStreamingPolicy::MeshStreamingPolicy(const Config& config)
		: _config{ config }
	{
		_freeSlots.reserve(config.slotCount);
		// 小さい番号から配る(スロット位置の決定性。テストの読みやすさ)。
		for (uint32_t slot = config.slotCount; slot-- > 0;)
		{
			_freeSlots.push_back(slot);
		}
	}

	uint32_t MeshStreamingPolicy::AddMesh(const MeshDesc& desc)
	{
		const size_t pageCount{ desc.pageSizes.size() };
		if (desc.firstDependency.size() != pageCount || desc.dependencyCount.size() != pageCount)
		{
			return 0xFFFFFFFFu;
		}
		Mesh mesh{};
		mesh.live = true;
		mesh.pages.resize(pageCount);
		mesh.dependencies.assign(desc.dependencies.begin(), desc.dependencies.end());
		for (size_t p = 0; p < pageCount; ++p)
		{
			Page& page{ mesh.pages[p] };
			page.size = desc.pageSizes[p];
			page.firstDependency = desc.firstDependency[p];
			page.dependencyCount = desc.dependencyCount[p];
			if (static_cast<uint64_t>(page.firstDependency) + page.dependencyCount > mesh.dependencies.size())
			{
				return 0xFFFFFFFFu;
			}
			for (uint32_t d = 0; d < page.dependencyCount; ++d)
			{
				if (mesh.dependencies[page.firstDependency + d] >= p)
				{
					return 0xFFFFFFFFu; // 依存は前のページだけ(循環しない)
				}
			}
		}
		uint32_t index;
		if (!_freeMeshes.empty())
		{
			index = _freeMeshes.back();
			_freeMeshes.pop_back();
			_meshes[index] = std::move(mesh);
		}
		else
		{
			index = static_cast<uint32_t>(_meshes.size());
			_meshes.push_back(std::move(mesh));
		}
		return index;
	}

	void MeshStreamingPolicy::RemoveMesh(const uint32_t meshIndex)
	{
		if (meshIndex >= _meshes.size() || !_meshes[meshIndex].live)
		{
			return;
		}
		Mesh& mesh{ _meshes[meshIndex] };
		for (Page& page : mesh.pages)
		{
			if (page.state == State::Resident)
			{
				_pendingSlots.push_back(PendingSlot{ page.slot, _frame + _config.slotReuseDelayFrames });
			}
			else if (page.state == State::Loading && _loading > 0)
			{
				--_loading;
			}
		}
		mesh = Mesh{};
		_freeMeshes.push_back(meshIndex);
	}

	void MeshStreamingPolicy::BeginFrame(const uint64_t frame)
	{
		_frame = frame;
		for (size_t i = 0; i < _pendingSlots.size();)
		{
			if (_pendingSlots[i].freeAtFrame <= frame)
			{
				_freeSlots.push_back(_pendingSlots[i].slot);
				_pendingSlots[i] = _pendingSlots.back();
				_pendingSlots.pop_back();
			}
			else
			{
				++i;
			}
		}
	}

	MeshStreamingPolicy::Page* MeshStreamingPolicy::Find(const PageRef page)
	{
		if (page.mesh >= _meshes.size() || !_meshes[page.mesh].live || page.page >= _meshes[page.mesh].pages.size())
		{
			return nullptr;
		}
		return &_meshes[page.mesh].pages[page.page];
	}

	const MeshStreamingPolicy::Page* MeshStreamingPolicy::Find(const PageRef page) const
	{
		return const_cast<MeshStreamingPolicy*>(this)->Find(page);
	}

	void MeshStreamingPolicy::OnUsed(const PageRef ref)
	{
		Page* const page{ Find(ref) };
		if (page == nullptr)
		{
			return;
		}
		page->lastUsed = _frame;
		if (page->state != State::Resident)
		{
			// GPU が見た常駐表と CPU の状態がずれた(同じフレームで追い出した等)。要求として扱う。
			MarkWanted(ref, 0.0f);
		}
	}

	void MeshStreamingPolicy::OnRequested(const PageRef ref, const float priority)
	{
		Page* const page{ Find(ref) };
		if (page == nullptr)
		{
			return;
		}
		if (page->state == State::Resident)
		{
			page->lastUsed = _frame; // 読み戻しの遅れの間に常駐した
			return;
		}
		MarkWanted(ref, priority);
	}

	void MeshStreamingPolicy::MarkWanted(const PageRef ref, const float priority)
	{
		// 自分と依存閉包: 常駐していれば「使った」、していなければ要る(優先度は依存へ引き継ぐ = 粗い側が先に読まれる)。
		Mesh& mesh{ _meshes[ref.mesh] };
		std::vector<uint32_t> stack{ ref.page };
		std::vector<uint8_t> visited(mesh.pages.size(), 0);
		while (!stack.empty())
		{
			const uint32_t index{ stack.back() };
			stack.pop_back();
			if (visited[index] != 0)
			{
				continue;
			}
			visited[index] = 1;
			Page& page{ mesh.pages[index] };
			if (page.state == State::Resident)
			{
				page.lastUsed = _frame;
			}
			else if (page.state != State::Failed)
			{
				page.wanted = true;
				page.lastWanted = _frame;
				page.priority = (std::max)(page.priority, priority);
			}
			for (uint32_t d = 0; d < page.dependencyCount; ++d)
			{
				stack.push_back(mesh.dependencies[page.firstDependency + d]);
			}
		}
	}

	void MeshStreamingPolicy::OnFeedbackLost()
	{
		for (Mesh& mesh : _meshes)
		{
			for (Page& page : mesh.pages)
			{
				if (page.state == State::Resident)
				{
					page.lastUsed = _frame;
				}
			}
		}
	}

	bool MeshStreamingPolicy::IsWantedNow(const Page& page) const
	{
		return page.wanted && page.lastWanted + _config.wantTimeoutFrames >= _frame;
	}

	std::vector<MeshStreamingPolicy::PageRef> MeshStreamingPolicy::TakeLoads()
	{
		struct Candidate final
		{
			PageRef ref;
			float priority;
		};
		std::vector<Candidate> candidates;
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			Mesh& mesh{ _meshes[m] };
			if (!mesh.live)
			{
				continue;
			}
			for (uint32_t p = 0; p < mesh.pages.size(); ++p)
			{
				Page& page{ mesh.pages[p] };
				if (page.state == State::Absent && page.wanted && !IsWantedNow(page))
				{
					page.wanted = false; // 要求が途絶えた
					page.priority = 0.0f;
				}
				if (page.state == State::Absent && IsWantedNow(page))
				{
					candidates.push_back(Candidate{ PageRef{ m, p }, page.priority });
				}
			}
		}
		std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b)
		{
			if (a.priority != b.priority)
			{
				return a.priority > b.priority;
			}
			if (a.ref.mesh != b.ref.mesh)
			{
				return a.ref.mesh < b.ref.mesh;
			}
			return a.ref.page < b.ref.page; // 同じ優先度なら粗い(前の)ページから
		});
		std::vector<PageRef> loads;
		for (const Candidate& candidate : candidates)
		{
			if (_loading >= _config.maxLoadsInFlight)
			{
				break;
			}
			Find(candidate.ref)->state = State::Loading;
			++_loading;
			loads.push_back(candidate.ref);
		}
		return loads;
	}

	void MeshStreamingPolicy::OnLoaded(const PageRef ref, const bool succeeded)
	{
		Page* const page{ Find(ref) };
		if (page == nullptr || page->state != State::Loading)
		{
			return;
		}
		if (_loading > 0)
		{
			--_loading;
		}
		page->state = succeeded ? State::Loaded : State::Failed;
	}

	std::vector<MeshStreamingPolicy::PageRef> MeshStreamingPolicy::TakeCancelledLoads()
	{
		// 読み込み中・読み込み済みで、要求が途絶えたページは捨てる(読み込み済みのバイト列は MeshStreamer が持つ)。
		std::vector<PageRef> cancelled;
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			Mesh& mesh{ _meshes[m] };
			if (!mesh.live)
			{
				continue;
			}
			for (uint32_t p = 0; p < mesh.pages.size(); ++p)
			{
				Page& page{ mesh.pages[p] };
				if ((page.state == State::Loading || page.state == State::Loaded) && !IsWantedNow(page))
				{
					if (page.state == State::Loading && _loading > 0)
					{
						--_loading;
					}
					page.state = State::Absent;
					page.wanted = false;
					page.priority = 0.0f;
					cancelled.push_back(PageRef{ m, p });
				}
			}
		}
		return cancelled;
	}

	bool MeshStreamingPolicy::DependenciesResident(const uint32_t meshIndex, const Page& page) const
	{
		const Mesh& mesh{ _meshes[meshIndex] };
		for (uint32_t d = 0; d < page.dependencyCount; ++d)
		{
			if (mesh.pages[mesh.dependencies[page.firstDependency + d]].state != State::Resident)
			{
				return false;
			}
		}
		return true;
	}

	std::vector<std::vector<uint8_t>> MeshStreamingPolicy::BuildProtectedDependencies() const
	{
		std::vector<std::vector<uint8_t>> protectedPages(_meshes.size());
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			const Mesh& mesh{ _meshes[m] };
			protectedPages[m].assign(mesh.pages.size(), 0);
			if (!mesh.live)
			{
				continue;
			}
			std::vector<uint32_t> stack;
			for (uint32_t p = 0; p < mesh.pages.size(); ++p)
			{
				const Page& page{ mesh.pages[p] };
				const bool waiting{ page.state == State::Loading || page.state == State::Loaded
					|| (page.state == State::Absent && IsWantedNow(page)) };
				if (!waiting)
				{
					continue;
				}
				for (uint32_t d = 0; d < page.dependencyCount; ++d)
				{
					stack.push_back(mesh.dependencies[page.firstDependency + d]);
				}
				while (!stack.empty())
				{
					const uint32_t index{ stack.back() };
					stack.pop_back();
					if (protectedPages[m][index] != 0)
					{
						continue;
					}
					protectedPages[m][index] = 1;
					const Page& dependency{ mesh.pages[index] };
					for (uint32_t d = 0; d < dependency.dependencyCount; ++d)
					{
						stack.push_back(mesh.dependencies[dependency.firstDependency + d]);
					}
				}
			}
		}
		return protectedPages;
	}

	bool MeshStreamingPolicy::FindEvictionCandidate(PageRef& outPage, const std::vector<std::vector<uint8_t>>& protectedPages) const
	{
		bool found{ false };
		uint64_t oldest{ 0 };
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			const Mesh& mesh{ _meshes[m] };
			if (!mesh.live)
			{
				continue;
			}
			for (uint32_t p = 0; p < mesh.pages.size(); ++p)
			{
				const Page& page{ mesh.pages[p] };
				if (page.state != State::Resident || page.dependents != 0
					|| page.lastUsed + _config.evictGraceFrames > _frame || protectedPages[m][p] != 0)
				{
					continue; // 依存されている・猶予中・待っているページの依存閉包(導入中のページの依存も含む)は追い出さない
				}
				if (!found || page.lastUsed < oldest)
				{
					found = true;
					oldest = page.lastUsed;
					outPage = PageRef{ m, p };
				}
			}
		}
		return found;
	}

	void MeshStreamingPolicy::Evict(const PageRef ref, std::vector<Eviction>& outEvictions)
	{
		Mesh& mesh{ _meshes[ref.mesh] };
		Page& page{ mesh.pages[ref.page] };
		for (uint32_t d = 0; d < page.dependencyCount; ++d)
		{
			Page& dependency{ mesh.pages[mesh.dependencies[page.firstDependency + d]] };
			if (dependency.dependents > 0)
			{
				--dependency.dependents;
			}
		}
		outEvictions.push_back(Eviction{ ref, page.slot });
		_pendingSlots.push_back(PendingSlot{ page.slot, _frame + _config.slotReuseDelayFrames });
		page.state = State::Absent;
		page.slot = 0xFFFFFFFFu;
		page.wanted = false;
		page.priority = 0.0f;
		++_evictions;
	}

	std::vector<MeshStreamingPolicy::Install> MeshStreamingPolicy::TakeInstalls(const uint64_t maxBytes, std::vector<Eviction>& outEvictions)
	{
		// 導入の順: 優先度の高い順 → 粗い順。依存が揃ったものだけ(依存は前のページなので、同じフレームに依存と続けて導入できる)。
		std::vector<std::pair<PageRef, float>> loaded;
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			const Mesh& mesh{ _meshes[m] };
			if (!mesh.live)
			{
				continue;
			}
			for (uint32_t p = 0; p < mesh.pages.size(); ++p)
			{
				if (mesh.pages[p].state == State::Loaded)
				{
					loaded.emplace_back(PageRef{ m, p }, mesh.pages[p].priority);
				}
			}
		}
		std::sort(loaded.begin(), loaded.end(), [](const auto& a, const auto& b)
		{
			if (a.second != b.second)
			{
				return a.second > b.second;
			}
			if (a.first.mesh != b.first.mesh)
			{
				return a.first.mesh < b.first.mesh;
			}
			return a.first.page < b.first.page;
		});

		std::vector<Install> installs;
		uint64_t bytes{ 0 };
		// 空きを待っているページの数。再利用待ちのスロット(追い出し済み・遅延中)はこれらに回るので、その数を超えた分だけ追い出す
		// (同じ導入のために毎フレーム別のページを追い出し続けない)。
		uint32_t waitingForSlot{ 0 };
		const std::vector<std::vector<uint8_t>> protectedPages{ loaded.empty() ? std::vector<std::vector<uint8_t>>{} : BuildProtectedDependencies() };
		bool progressed{ true };
		std::vector<uint8_t> done(loaded.size(), 0);
		std::vector<uint8_t> counted(loaded.size(), 0); // waitingForSlot に数えたか(繰り返しの 2 周目で二重に数えない)
		// 依存と同じフレームに導入できるよう、進みが無くなるまで繰り返す(ページ数は小さい)。
		while (progressed)
		{
			progressed = false;
			for (size_t i = 0; i < loaded.size(); ++i)
			{
				if (done[i] != 0)
				{
					continue;
				}
				const PageRef ref{ loaded[i].first };
				Mesh& mesh{ _meshes[ref.mesh] };
				Page& page{ mesh.pages[ref.page] };
				if (!DependenciesResident(ref.mesh, page))
				{
					continue;
				}
				if (bytes + page.size > maxBytes && !installs.empty())
				{
					return installs; // 今フレームの量を使い切った(最低 1 件は通す)
				}
				uint32_t slot;
				if (!_freeSlots.empty())
				{
					slot = _freeSlots.back();
					_freeSlots.pop_back();
				}
				else
				{
					if (counted[i] == 0)
					{
						counted[i] = 1;
						++waitingForSlot;
					}
					else
					{
						continue; // この呼び出しで既に判断した(追い出し済み or 再利用待ちに回る)
					}
					if (waitingForSlot <= _pendingSlots.size())
					{
						continue; // 再利用待ちのスロットがこのページに回る(追い出しは要らない)
					}
					PageRef victim{};
					if (!FindEvictionCandidate(victim, protectedPages))
					{
						continue; // 不足: 追い出せるページが無い(待つ)
					}
					Evict(victim, outEvictions);
					// 追い出したスロットは遅延の後にしか使えない。今フレームは他の空きも無いので待つ。
					continue;
				}
				page.state = State::Resident;
				page.slot = slot;
				page.lastUsed = _frame;
				for (uint32_t d = 0; d < page.dependencyCount; ++d)
				{
					++mesh.pages[mesh.dependencies[page.firstDependency + d]].dependents;
				}
				installs.push_back(Install{ ref, slot });
				bytes += page.size;
				done[i] = 1;
				progressed = true;
				++_installs;
			}
		}
		return installs;
	}

	bool MeshStreamingPolicy::IsResident(const PageRef ref) const
	{
		const Page* const page{ Find(ref) };
		return page != nullptr && page->state == State::Resident;
	}

	bool MeshStreamingPolicy::IsLoaded(const PageRef ref) const
	{
		const Page* const page{ Find(ref) };
		return page != nullptr && page->state == State::Loaded;
	}

	uint64_t MeshStreamingPolicy::LastUsedFrame(const PageRef ref) const
	{
		const Page* const page{ Find(ref) };
		return page != nullptr ? page->lastUsed : 0;
	}

	bool MeshStreamingPolicy::HasPendingWork() const
	{
		const Stats stats{ GetStats() };
		// 読み込み中・読むべきなのにまだ読んでいない・依存が揃っていて空きスロットもあるのに入っていない、が無ければ収束。
		const bool installable{ stats.loadedWaitingSlot > 0 && (stats.freeSlots > 0 || !_pendingSlots.empty()) };
		return stats.loading > 0 || stats.wantedNotLoaded > 0 || installable;
	}

	MeshStreamingPolicy::Stats MeshStreamingPolicy::GetStats() const
	{
		Stats stats{};
		stats.freeSlots = static_cast<uint32_t>(_freeSlots.size());
		stats.loading = _loading;
		stats.installs = _installs;
		stats.evictions = _evictions;
		for (uint32_t m = 0; m < _meshes.size(); ++m)
		{
			const Mesh& mesh{ _meshes[m] };
			if (!mesh.live)
			{
				continue;
			}
			++stats.meshes;
			for (const Page& page : mesh.pages)
			{
				switch (page.state)
				{
				case State::Resident:
					++stats.residentPages;
					break;
				case State::Loaded:
					if (DependenciesResident(m, page))
					{
						++stats.loadedWaitingSlot;
					}
					else
					{
						++stats.loadedWaitingDependencies;
					}
					break;
				case State::Failed:
					++stats.failedPages;
					break;
				case State::Absent:
					if (IsWantedNow(page))
					{
						++stats.wantedNotLoaded;
					}
					break;
				case State::Loading:
					break;
				}
			}
		}
		return stats;
	}
}
