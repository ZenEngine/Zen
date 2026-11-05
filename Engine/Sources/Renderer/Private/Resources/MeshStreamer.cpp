#include <ZnRenderer/MeshStreamer.h>
#include <ZnMeshCook/MeshStreamingLayout.h> // PatchMeshStreamingPageForSlot(cook とテストと共有する唯一の書き換え)
#include <ZnMeshCook/RenderMesh.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnRenderer/MeshStreamingPolicy.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <algorithm>
#include <cstring>
#include <offsetAllocator.hpp>
#include <cstdint>
#include <cstddef>
#include <vector>
#include <memory>
#include <string>
#include <utility>

// メッシュのページストリーミングの GPU 側(Docs/Design/MeshStreaming.md §5〜§7)。
namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogMeshStreaming, Info, All);

	namespace
	{
		CVarInt GCVarMeshStreaming(u8"r.MeshStreaming", 1,
			u8"メッシュのページストリーミングの要求: 0 = 要求を出さない(根と常駐済みだけで描く。切り分け用) 1 = 出す");
		CVarInt GCVarMeshStreamingMaxUploadMB(u8"r.MeshStreaming.MaxUploadMBPerFrame", 16,
			u8"メッシュのページを 1 フレームに GPU へ送る量の上限(MB)");
		CVarInt GCVarMeshStreamingForceAll(u8"r.MeshStreaming.ForceAllResident", 0,
			u8"1 = 登録したメッシュの全ページを要求し続ける(比較・切り分け用。プールが足りなければ不足として統計に出る)");

		// プール: 全読み手(カリング・メッシュシェーダ・リゾルブ・レガシー描画の頂点取得)のアクセス。BLAS の構築は
		// RayTracingScene が構築直前に Barrier(CopyDst, AccelStructBuild) を出す(MeshStreaming.md §6.2)。
		constexpr rhi::PipelineAccess kPoolSteadyAccess{
			rhi::PipelineAccess::SrvCompute | rhi::PipelineAccess::SrvNonPixel | rhi::PipelineAccess::SrvPixel };
		constexpr rhi::PipelineAccess kResidencySteadyAccess{ rhi::PipelineAccess::SrvCompute };
		constexpr rhi::PipelineAccess kStampSteadyAccess{ rhi::PipelineAccess::UavCompute };
		constexpr uint64_t kRawViewLimitBytes{ (1ull << 27) * 4ull }; // raw SRV の要素数の上限(512 MB)
		constexpr uint32_t kFeedbackRecordBytes{ 12 };                // {streamKey, page, priority}
		constexpr uint32_t kFeedbackHeaderBytes{ 16 };                // [0] = 件数
		constexpr uint32_t kMaxReadbackSlots{ 16 };

		[[nodiscard]] constexpr uint64_t MeshStreamerAlignUp(const uint64_t value, const uint64_t alignment) noexcept
		{
			return (value + alignment - 1) / alignment * alignment;
		}
	}

	struct MeshStreamer::Entry final
	{
		bool live{ false };
		uint32_t generation{ 0 };
		uint32_t policyMesh{ 0xFFFFFFFFu };
		OffsetAllocator::Allocation rootAllocation{};
		OffsetAllocator::Allocation pageTableAllocation{};
		uint64_t rootOffset{ 0 };
		uint64_t rootBytes{ 0 };
		uint32_t pageTableBase{ 0 };
		uint32_t meshletViewOffset{ 32 };
		uint32_t rootClusterCount{ 0 };
		uint32_t vertexSrv{ 0xFFFFFFFFu };
		uint32_t meshletSrv{ 0xFFFFFFFFu };
		std::vector<MeshStreamingPage> pages{};
		std::vector<uint32_t> pageSizes{};
		std::vector<uint32_t> firstDependency{};
		std::vector<uint32_t> dependencyCount{};
		std::vector<uint32_t> dependencies{};
		std::vector<StaticMeshMeshlet> pageHeaders{}; // cook 時のヘッダ(クラスタ [rootClusterCount, clusterCount))
		uint32_t maxMaterialSlot{ 0 };                 // ページのクラスタの材質の上限 = サブメッシュの slot の最大(導入時の検査)
		std::shared_ptr<IMeshPageSource> source{};
		std::vector<std::vector<std::byte>> loadedBytes{}; // ページごと(読み込み済みで導入待ちの間だけ)
		std::vector<uint8_t> outstanding{};                // ページごとに読み込みを出しているか
		bool rootStaged{ false };
		uint64_t rootUploadFrame{ 0 }; // 根ブロックのコピーをグラフへ積んだストリーマのフレーム(0 = まだ)
	};

	uint32_t MeshStreamer::MakeStreamKey(const uint32_t index, const uint32_t generation) noexcept
	{
		return (index & 0xFFFFFu) | ((generation & 0xFFFu) << 20);
	}

	MeshStreamer::MeshStreamer(rhi::Device& device, const Config& config)
		: _device{ device }
		, _config{ config }
	{
		const uint64_t rootBytes{ MeshStreamerAlignUp((std::max)(config.rootPoolBytes, uint64_t{ kSlotBytes }), kSlotBytes) };
		uint64_t pageBytes{ MeshStreamerAlignUp(config.pagePoolBytes, kSlotBytes) };
		if (rootBytes + pageBytes > kRawViewLimitBytes)
		{
			ZEN_LOG(LogMeshStreaming, Warning,
				u8"メッシュのページプール(根 {Root} MB + ページ {Page} MB)が 512 MB を超えるので、ページの領域を縮めます(raw SRV の上限)",
				rootBytes >> 20, pageBytes >> 20);
			pageBytes = rootBytes < kRawViewLimitBytes ? (kRawViewLimitBytes - rootBytes) / kSlotBytes * kSlotBytes : 0;
		}
		_pageArenaOffset = rootBytes;
		_slotCount = static_cast<uint32_t>(pageBytes / kSlotBytes);
		if (_slotCount == 0 || config.pageTableCapacity == 0)
		{
			ZEN_LOG(LogMeshStreaming, Error, u8"メッシュのページプールを作れません(スロット 0)。ページ化メッシュは描かれません");
			return;
		}

		rhi::BufferDesc poolDesc{};
		poolDesc.sizeInBytes = rootBytes + pageBytes;
		poolDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		poolDesc.memory = rhi::MemoryAccess::GpuOnly;
		poolDesc.debugName = u8"MeshStreamingPool";
		_pool = device.CreateBuffer(poolDesc);

		rhi::BufferDesc residencyDesc{};
		residencyDesc.sizeInBytes = uint64_t{ config.pageTableCapacity } * 4u;
		residencyDesc.usage = rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		residencyDesc.memory = rhi::MemoryAccess::GpuOnly;
		residencyDesc.debugName = u8"MeshStreamingResidency";
		_residency = device.CreateBuffer(residencyDesc);

		rhi::BufferDesc stampDesc{ residencyDesc };
		stampDesc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource | rhi::BufferUsage::CopyDst;
		stampDesc.debugName = u8"MeshStreamingRequestStamps";
		_stamps = device.CreateBuffer(stampDesc);

		rhi::BufferDesc zerosDesc{};
		zerosDesc.sizeInBytes = kFeedbackHeaderBytes;
		zerosDesc.usage = rhi::BufferUsage::CopySrc;
		zerosDesc.memory = rhi::MemoryAccess::Upload;
		zerosDesc.debugName = u8"MeshStreamingZeros";
		_zeros = device.CreateBuffer(zerosDesc);
		if (!_pool.IsValid() || !_residency.IsValid() || !_stamps.IsValid() || !_zeros.IsValid())
		{
			ZEN_LOG(LogMeshStreaming, Error, u8"メッシュのページプールの GPU バッファを作れません。ページ化メッシュは描かれません");
			return;
		}
		std::memset(device.GetMappedAddress(_zeros), 0, kFeedbackHeaderBytes);
		_stampUav = device.GetUavIndex(_stamps);

		_rootAllocator = std::make_unique<OffsetAllocator::Allocator>(static_cast<uint32_t>(rootBytes / 16u));
		_pageTableAllocator = std::make_unique<OffsetAllocator::Allocator>(config.pageTableCapacity);
		MeshStreamingPolicy::Config policyConfig{};
		policyConfig.slotCount = _slotCount;
		policyConfig.evictGraceFrames = config.evictGraceFrames;
		policyConfig.slotReuseDelayFrames = rhi::MaxFramesInFlight + 1;
		policyConfig.wantTimeoutFrames = (std::max)(config.wantTimeoutFrames, rhi::MaxFramesInFlight + 2);
		policyConfig.maxLoadsInFlight = config.maxLoadsInFlight;
		_policy = std::make_unique<MeshStreamingPolicy>(policyConfig);
	}

	MeshStreamer::~MeshStreamer()
	{
		for (const std::unique_ptr<Entry>& entry : _entries)
		{
			if (entry && entry->live)
			{
				_device.ReleaseBufferRangeSrv(entry->vertexSrv);
				_device.ReleaseBufferRangeSrv(entry->meshletSrv);
			}
		}
		for (DeferredRelease& release : _deferred)
		{
			_device.ReleaseBufferRangeSrv(release.vertexSrv);
			_device.ReleaseBufferRangeSrv(release.meshletSrv);
		}
		for (const ReadbackSlot& slot : _readbacks)
		{
			if (slot.buffer.IsValid()) { _device.DestroyBuffer(slot.buffer); }
		}
		for (const rhi::BufferHandle buffer : _stagingRing)
		{
			if (buffer.IsValid()) { _device.DestroyBuffer(buffer); }
		}
		for (const rhi::BufferHandle buffer : { _pool, _residency, _stamps, _zeros })
		{
			if (buffer.IsValid()) { _device.DestroyBuffer(buffer); }
		}
	}

	bool MeshStreamer::IsAvailable() const noexcept
	{
		return _policy != nullptr;
	}

	void MeshStreamer::Stage(const uint32_t target, const uint64_t dstOffset, const void* data, const uint64_t size)
	{
		if (size == 0)
		{
			return;
		}
		const uint64_t srcOffset{ MeshStreamerAlignUp(_staged.size(), 16) };
		_staged.resize(static_cast<size_t>(srcOffset + size));
		std::memcpy(_staged.data() + srcOffset, data, static_cast<size_t>(size));
		_copies.push_back(CopyOp{ target, dstOffset, srcOffset, size });
	}

	void MeshStreamer::StageResidency(const Entry& entry, const uint32_t page, const uint32_t value)
	{
		Stage(1, (uint64_t{ entry.pageTableBase } + page) * 4u, &value, sizeof(value));
	}

	void MeshStreamer::LogResidencyChange(const uint32_t entryIndex)
	{
		constexpr size_t kLimit{ size_t{ 1 } << 16 };
		_residencyLog.push_back(entryIndex);
		if (_residencyLog.size() > kLimit)
		{
			const size_t drop{ _residencyLog.size() / 2 };
			_residencyLog.erase(_residencyLog.begin(), _residencyLog.begin() + static_cast<std::ptrdiff_t>(drop));
			_residencyLogBase += drop;
		}
	}

	bool MeshStreamer::Register(const RenderMeshView& view, std::shared_ptr<IMeshPageSource> source,
		MeshStreamingRegistration& out, std::string* outError)
	{
		const auto fail{ [&](const char* message)
		{
			++_registrationFailures;
			if (outError != nullptr)
			{
				*outError = message;
			}
			return false;
		} };
		const MeshStreamingView& streaming{ view.streaming };
		if (!IsAvailable())
		{
			return fail("メッシュのページプールが無い");
		}
		if (!streaming.paged || streaming.rootBlock.empty() || source == nullptr)
		{
			return fail("ページ化メッシュでない / 根ブロックが無い / 読み出し元が無い");
		}
		const uint32_t pageCount{ static_cast<uint32_t>(streaming.pages.size()) };
		// 階層カリングの木(MeshletHierarchyCull.md §2.1)は根ブロックの直後(16 B 境界)に同じ割り当てで置く(常駐・解放が根と同じ)。
		const uint64_t rootSpan{ MeshStreamerAlignUp(streaming.rootBlock.size(), 16) };
		const uint64_t hierarchyBytes{ view.meshletHierarchy.size() * sizeof(uint32_t) };
		const uint64_t rootBytes{ rootSpan + hierarchyBytes };
		const uint64_t poolBytes{ _device.GetBufferDesc(_pool).sizeInBytes };

		const OffsetAllocator::Allocation rootAllocation{ _rootAllocator->allocate(static_cast<uint32_t>(MeshStreamerAlignUp(rootBytes, 16) / 16u)) };
		if (rootAllocation.offset == OffsetAllocator::Allocation::NO_SPACE)
		{
			return fail("根の領域が足りない(r.MeshStreaming.RootPoolMB)");
		}
		const OffsetAllocator::Allocation pageTableAllocation{ _pageTableAllocator->allocate((std::max)(pageCount, 1u)) };
		if (pageTableAllocation.offset == OffsetAllocator::Allocation::NO_SPACE)
		{
			_rootAllocator->free(rootAllocation);
			return fail("ページ表が足りない");
		}
		const uint64_t rootOffset{ uint64_t{ rootAllocation.offset } * 16u };
		const uint32_t vertexSrv{ _device.CreateBufferRangeSrv(_pool, rootOffset, poolBytes - rootOffset) };
		const uint32_t meshletSrv{ _device.CreateBufferRangeSrv(_pool, rootOffset + streaming.root.meshletViewOffset,
			poolBytes - rootOffset - streaming.root.meshletViewOffset) };
		if (vertexSrv == rhi::InvalidBindlessIndex || meshletSrv == rhi::InvalidBindlessIndex)
		{
			_device.ReleaseBufferRangeSrv(vertexSrv);
			_device.ReleaseBufferRangeSrv(meshletSrv);
			_rootAllocator->free(rootAllocation);
			_pageTableAllocator->free(pageTableAllocation);
			return fail("範囲 SRV を作れない");
		}

		uint32_t index;
		if (!_freeEntries.empty())
		{
			index = _freeEntries.back();
			_freeEntries.pop_back();
		}
		else
		{
			index = static_cast<uint32_t>(_entries.size());
			_entries.push_back(std::make_unique<Entry>());
		}
		if (index > 0xFFFFFu)
		{
			_freeEntries.push_back(index);
			_device.ReleaseBufferRangeSrv(vertexSrv);
			_device.ReleaseBufferRangeSrv(meshletSrv);
			_rootAllocator->free(rootAllocation);
			_pageTableAllocator->free(pageTableAllocation);
			return fail("登録数の上限(2^20)");
		}
		Entry& entry{ *_entries[index] };
		const uint32_t generation{ entry.generation + 1 };
		entry = Entry{};
		entry.live = true;
		entry.generation = generation;
		entry.rootAllocation = rootAllocation;
		entry.pageTableAllocation = pageTableAllocation;
		entry.rootOffset = rootOffset;
		entry.rootBytes = rootBytes;
		entry.pageTableBase = pageTableAllocation.offset;
		entry.meshletViewOffset = streaming.root.meshletViewOffset;
		entry.rootClusterCount = streaming.rootClusterCount;
		entry.vertexSrv = vertexSrv;
		entry.meshletSrv = meshletSrv;
		entry.pages.assign(streaming.pages.begin(), streaming.pages.end());
		entry.dependencies.assign(streaming.dependencies.begin(), streaming.dependencies.end());
		for (const MeshStreamingPage& page : entry.pages)
		{
			entry.pageSizes.push_back(page.dataSize);
			entry.firstDependency.push_back(page.firstDependency);
			entry.dependencyCount.push_back(page.dependencyCount);
		}
		const auto* headers{ reinterpret_cast<const StaticMeshMeshlet*>(streaming.rootBlock.data() + streaming.root.meshletViewOffset) };
		entry.pageHeaders.assign(headers + streaming.rootClusterCount, headers + streaming.clusterCount);
		for (const StaticMeshSubMesh& subMesh : view.subMeshes)
		{
			entry.maxMaterialSlot = subMesh.materialSlot > entry.maxMaterialSlot ? subMesh.materialSlot : entry.maxMaterialSlot;
		}
		entry.source = std::move(source);
		entry.loadedBytes.resize(pageCount);
		entry.outstanding.assign(pageCount, 0);
		entry.policyMesh = _policy->AddMesh(MeshStreamingPolicy::MeshDesc{
			entry.pageSizes, entry.firstDependency, entry.dependencyCount, entry.dependencies });
		if (entry.policyMesh == 0xFFFFFFFFu)
		{
			entry.live = false;
			_freeEntries.push_back(index);
			_device.ReleaseBufferRangeSrv(vertexSrv);
			_device.ReleaseBufferRangeSrv(meshletSrv);
			_rootAllocator->free(rootAllocation);
			_pageTableAllocator->free(pageTableAllocation);
			return fail("ページの依存の表が不正");
		}
		if (_entryOfPolicyMesh.size() <= entry.policyMesh)
		{
			_entryOfPolicyMesh.resize(entry.policyMesh + 1, 0xFFFFFFFFu);
		}
		_entryOfPolicyMesh[entry.policyMesh] = index;

		// 根ブロック: ストリーミングヘッダ {pageTableBase, streamKey, pageCount, flags} を実値にして置く。
		std::vector<std::byte> root(streaming.rootBlock.begin(), streaming.rootBlock.end());
		// cook の形式の印(箱・LOD0 識別)は保持し、登録ごとの値だけ更新する。
		uint32_t cookFlags{};
		std::memcpy(&cookFlags, root.data() + streaming.root.streamHeaderOffset + 12u, sizeof(cookFlags));
		const uint32_t header[4]{ entry.pageTableBase, MakeStreamKey(index, generation), pageCount,
			kMeshStreamingHeaderFlagPaged | (cookFlags & kMeshStreamingHeaderFlagLeafMarker)
				| (streaming.clusterBoxes.empty() ? 0u : kMeshStreamingHeaderFlagClusterBoxes) };
		std::memcpy(root.data() + streaming.root.streamHeaderOffset, header, sizeof(header));
		Stage(0, rootOffset, root.data(), root.size());
		if (hierarchyBytes > 0)
		{
			Stage(0, rootOffset + rootSpan, view.meshletHierarchy.data(), hierarchyBytes);
		}
		// 根は登録したフレームに必ず送る(描画・代用形状の前提)。その分はこのフレームのページ導入の予算から引く(MeshStreaming.md §6.2)。
		_stagedRootBytes += root.size() + hierarchyBytes;
		// このメッシュのページ表の範囲を 0 にする(前の持ち主の常駐・印を引き継がない)。
		const std::vector<uint32_t> zeros((std::max)(pageCount, 1u), 0u);
		Stage(1, uint64_t{ entry.pageTableBase } * 4u, zeros.data(), zeros.size() * 4u);
		Stage(2, uint64_t{ entry.pageTableBase } * 4u, zeros.data(), zeros.size() * 4u);
		entry.rootStaged = true;
		_rootBytesUsed += rootBytes;

		out = MeshStreamingRegistration{};
		out.handle = MeshStreamingHandle{ index, generation };
		out.hierarchyOffsetBytes = hierarchyBytes > 0 ? static_cast<uint32_t>(rootSpan - streaming.root.meshletViewOffset) : 0u;
		out.pool = _pool;
		out.rootOffsetBytes = rootOffset;
		out.vertexSrv = vertexSrv;
		out.meshletSrv = meshletSrv;
		return true;
	}

	MeshStreamer::Entry* MeshStreamer::FindEntry(const MeshStreamingHandle handle)
	{
		if (handle.index >= _entries.size())
		{
			return nullptr;
		}
		Entry* const entry{ _entries[handle.index].get() };
		return entry != nullptr && entry->live && entry->generation == handle.generation ? entry : nullptr;
	}

	MeshStreamer::Entry* MeshStreamer::FindEntryByStreamKey(const uint32_t streamKey)
	{
		const uint32_t index{ streamKey & 0xFFFFFu };
		if (index >= _entries.size())
		{
			return nullptr;
		}
		Entry* const entry{ _entries[index].get() };
		return entry != nullptr && entry->live && MakeStreamKey(index, entry->generation) == streamKey ? entry : nullptr;
	}

	void MeshStreamer::Unregister(const MeshStreamingHandle handle)
	{
		Entry* const entry{ FindEntry(handle) };
		if (entry == nullptr)
		{
			return;
		}
		for (uint32_t page = 0; page < entry->outstanding.size(); ++page)
		{
			if (entry->outstanding[page] != 0)
			{
				entry->source->Cancel(page);
			}
		}
		_policy->RemoveMesh(entry->policyMesh);
		_entryOfPolicyMesh[entry->policyMesh] = 0xFFFFFFFFu;
		DeferredRelease release{};
		release.deviceFrame = _device.FrameCount();
		release.vertexSrv = entry->vertexSrv;
		release.meshletSrv = entry->meshletSrv;
		release.root = entry->rootAllocation;
		release.pageTable = entry->pageTableAllocation;
		_deferred.push_back(std::move(release));
		_rootBytesUsed -= (std::min)(_rootBytesUsed, entry->rootBytes);
		const uint32_t generation{ entry->generation };
		*entry = Entry{};
		entry->generation = generation; // 次の登録で +1(古い streamKey を拒む)
		_freeEntries.push_back(handle.index);
	}

	bool MeshStreamer::IsRootPublished(const MeshStreamingHandle handle) const
	{
		const Entry* const entry{ const_cast<MeshStreamer*>(this)->FindEntry(handle) };
		return entry != nullptr && entry->rootUploadFrame != 0 && _frame > entry->rootUploadFrame;
	}

	void MeshStreamer::ReleaseDeferred()
	{
		const uint64_t now{ _device.FrameCount() };
		for (size_t i = 0; i < _deferred.size();)
		{
			if (now >= _deferred[i].deviceFrame + rhi::MaxFramesInFlight + 1)
			{
				_device.ReleaseBufferRangeSrv(_deferred[i].vertexSrv);
				_device.ReleaseBufferRangeSrv(_deferred[i].meshletSrv);
				_rootAllocator->free(_deferred[i].root);
				_pageTableAllocator->free(_deferred[i].pageTable);
				_deferred[i] = std::move(_deferred.back());
				_deferred.pop_back();
			}
			else
			{
				++i;
			}
		}
	}

	void MeshStreamer::BeginFrame()
	{
		if (!IsAvailable())
		{
			return;
		}
		++_frame;
		ReleaseDeferred();
		_policy->BeginFrame(_frame);
		if (_lostFeedbackPending)
		{
			_policy->OnFeedbackLost();
			_lostFeedbackPending = false;
		}
		ProcessReadbacks();
		if (GCVarMeshStreamingForceAll.Get() != 0)
		{
			for (const std::unique_ptr<Entry>& entry : _entries)
			{
				if (entry == nullptr || !entry->live)
				{
					continue;
				}
				for (uint32_t page = 0; page < entry->pages.size(); ++page)
				{
					_policy->OnRequested(MeshStreamingPolicy::PageRef{ entry->policyMesh, page }, 0.0f);
				}
			}
		}
		PumpLoads();
		// 導入 / 追い出しは AddUploadPasses で決める(同期点で登録された根の量を引いてからページの予算を決める)。
	}

	uint32_t MeshStreamer::StreamKeyOf(const MeshStreamingHandle handle) const
	{
		const Entry* const entry{ const_cast<MeshStreamer*>(this)->FindEntry(handle) };
		return entry != nullptr ? MakeStreamKey(handle.index, entry->generation) : 0u;
	}

	void MeshStreamer::SubmitFeedback(const Span<const MeshStreamingFeedbackRecord> used, const Span<const MeshStreamingFeedbackRecord> requested,
		const bool useOverflowed, const bool requestOverflowed, const uint64_t streamerFrame)
	{
		if (!IsAvailable())
		{
			return;
		}
		if (useOverflowed)
		{
			_policy->OnFeedbackLost(); // 使用リストは本来あふれない(容量 = スロット数)。欠けたら全部使ったとみなす
		}
		if (requestOverflowed)
		{
			++_requestOverflows;
		}
		const auto apply{ [&](const Span<const MeshStreamingFeedbackRecord> records, const bool isUse)
		{
			for (const MeshStreamingFeedbackRecord& record : records)
			{
				Entry* const entry{ FindEntryByStreamKey(record.streamKey) };
				if (entry == nullptr || record.page >= entry->pages.size())
				{
					continue; // 読み戻しの遅れの間に退役したメッシュ(番号を再利用した別のメッシュの記録も世代で弾く)
				}
				const MeshStreamingPolicy::PageRef ref{ entry->policyMesh, record.page };
				if (isUse)
				{
					_policy->OnUsed(ref);
				}
				else
				{
					_policy->OnRequested(ref, record.priority);
				}
			}
		} };
		apply(used, true);
		apply(requested, false);
		_lastFeedbackFrame = (std::max)(_lastFeedbackFrame, streamerFrame);
		++_feedbackFramesProcessed;
	}

	void MeshStreamer::ProcessReadbacks()
	{
		const uint64_t now{ _device.FrameCount() };
		for (ReadbackSlot& slot : _readbacks)
		{
			if (!slot.armed || now < slot.deviceFrame + rhi::MaxFramesInFlight)
			{
				continue;
			}
			slot.armed = false;
			const auto* const bytes{ static_cast<const std::byte*>(_device.GetMappedAddress(slot.buffer)) };
			if (bytes == nullptr)
			{
				_policy->OnFeedbackLost();
				continue;
			}
			const auto readList{ [](const std::byte* region, const uint32_t capacity, bool& outOverflowed)
			{
				uint32_t count;
				std::memcpy(&count, region, sizeof(count));
				outOverflowed = count > capacity;
				count = (std::min)(count, capacity);
				std::vector<MeshStreamingFeedbackRecord> records(count);
				for (uint32_t i = 0; i < count; ++i)
				{
					uint32_t raw[3];
					std::memcpy(raw, region + kFeedbackHeaderBytes + uint64_t{ i } * kFeedbackRecordBytes, sizeof(raw));
					records[i].streamKey = raw[0];
					records[i].page = raw[1];
					std::memcpy(&records[i].priority, &raw[2], sizeof(float));
				}
				return records;
			} };
			const uint64_t useRegion{ kFeedbackHeaderBytes + uint64_t{ slot.useCapacity } * kFeedbackRecordBytes };
			bool useOverflowed{ false };
			bool requestOverflowed{ false };
			const std::vector<MeshStreamingFeedbackRecord> used{ readList(bytes, slot.useCapacity, useOverflowed) };
			const std::vector<MeshStreamingFeedbackRecord> requested{ readList(bytes + useRegion, slot.requestCapacity, requestOverflowed) };
			SubmitFeedback(used, requested, useOverflowed, requestOverflowed, slot.streamerFrame);
		}
	}

	void MeshStreamer::PumpLoads()
	{
		// 読み込みの結果。
		for (const std::unique_ptr<Entry>& entryPtr : _entries)
		{
			if (entryPtr == nullptr || !entryPtr->live)
			{
				continue;
			}
			Entry& entry{ *entryPtr };
			for (uint32_t page = 0; page < entry.outstanding.size(); ++page)
			{
				if (entry.outstanding[page] == 0)
				{
					continue;
				}
				std::vector<std::byte> bytes;
				const IMeshPageSource::Poll poll{ entry.source->TryTake(page, bytes) };
				if (poll == IMeshPageSource::Poll::Pending)
				{
					continue;
				}
				entry.outstanding[page] = 0;
				// 中身も確かめる(頂点参照・三角形のクラスタ内番号・多材質クラスタの範囲表。壊れたページは常駐にしない = 粗いまま描く)。
				const MeshStreamingPage& pageDesc{ entry.pages[page] };
				const uint32_t firstHeader{ pageDesc.firstCluster - entry.rootClusterCount };
				const bool ok{ poll == IMeshPageSource::Poll::Ready && ValidateMeshStreamingPage(pageDesc, bytes,
					Span<const StaticMeshMeshlet>{ entry.pageHeaders.data() + firstHeader, pageDesc.clusterCount }, entry.maxMaterialSlot) };
				if (!ok)
				{
					if (_loadFailures++ < 8)
					{
						ZEN_LOG(LogMeshStreaming, Error, u8"メッシュのページを読めません(ページ {Page}、大きさ {Got} / {Want})。粗いクラスタのまま描きます",
							page, bytes.size(), entry.pages[page].dataSize);
					}
				}
				else
				{
					entry.loadedBytes[page] = std::move(bytes);
				}
				_policy->OnLoaded(MeshStreamingPolicy::PageRef{ entry.policyMesh, page }, ok);
			}
		}
		// 要らなくなった読み込みを取り消す。
		for (const MeshStreamingPolicy::PageRef& ref : _policy->TakeCancelledLoads())
		{
			const uint32_t index{ ref.mesh < _entryOfPolicyMesh.size() ? _entryOfPolicyMesh[ref.mesh] : 0xFFFFFFFFu };
			if (index == 0xFFFFFFFFu)
			{
				continue;
			}
			Entry& entry{ *_entries[index] };
			if (entry.outstanding[ref.page] != 0)
			{
				entry.source->Cancel(ref.page);
				entry.outstanding[ref.page] = 0;
			}
			entry.loadedBytes[ref.page] = {};
		}
		// 新しい読み込み。
		for (const MeshStreamingPolicy::PageRef& ref : _policy->TakeLoads())
		{
			Entry& entry{ *_entries[_entryOfPolicyMesh[ref.mesh]] };
			const MeshStreamingPage& page{ entry.pages[ref.page] };
			entry.outstanding[ref.page] = 1;
			entry.source->Request(ref.page, page.dataOffset, page.dataSize);
		}
	}

	void MeshStreamer::ApplyInstallsAndEvictions()
	{
		// 1 フレームの転送 = 根ブロック(登録したフレームに必ず送る)+ ページ。根の分を引いた残りでページを導入する
		// (残りが 0 でも方針は最低 1 件は通す = ロードの山でもページが止まり続けない)。
		const uint64_t budget{ uint64_t{ static_cast<uint32_t>((std::max)(GCVarMeshStreamingMaxUploadMB.Get(), 1)) } << 20 };
		const uint64_t maxBytes{ budget > _stagedRootBytes ? budget - _stagedRootBytes : 0u };
		_pageBudgetLastFrame = maxBytes;
		std::vector<MeshStreamingPolicy::Eviction> evictions;
		const std::vector<MeshStreamingPolicy::Install> installs{ _policy->TakeInstalls(maxBytes, evictions) };
		for (const MeshStreamingPolicy::Eviction& eviction : evictions)
		{
			const Entry& entry{ *_entries[_entryOfPolicyMesh[eviction.page.mesh]] };
			StageResidency(entry, eviction.page.page, 0u);
			LogResidencyChange(_entryOfPolicyMesh[eviction.page.mesh]);
		}
		for (const MeshStreamingPolicy::Install& install : installs)
		{
			Entry& entry{ *_entries[_entryOfPolicyMesh[install.page.mesh]] };
			const MeshStreamingPage& page{ entry.pages[install.page.page] };
			std::vector<std::byte>& bytes{ entry.loadedBytes[install.page.page] };
			const uint64_t slotOffset{ _pageArenaOffset + uint64_t{ install.slot } * kSlotBytes };
			const uint32_t firstHeader{ page.firstCluster - entry.rootClusterCount };
			std::vector<StaticMeshMeshlet> headers(entry.pageHeaders.begin() + firstHeader,
				entry.pageHeaders.begin() + firstHeader + page.clusterCount);
			if (!PatchMeshStreamingPageForSlot(page, slotOffset - entry.rootOffset, bytes, headers))
			{
				// 起きないはず(大きさは読み込み時に確かめ、位置は 16 B 境界)。常駐にせず、粗いまま描く。
				ZEN_LOG(LogMeshStreaming, Error, u8"メッシュのページをスロットへ置けません(ページ {Page})", install.page.page);
				continue;
			}
			Stage(0, slotOffset, bytes.data(), bytes.size());
			Stage(0, entry.rootOffset + entry.meshletViewOffset + uint64_t{ page.firstCluster } * sizeof(StaticMeshMeshlet),
				headers.data(), headers.size() * sizeof(StaticMeshMeshlet));
			StageResidency(entry, install.page.page, 1u);
			LogResidencyChange(_entryOfPolicyMesh[install.page.mesh]);
			bytes = {};
			_lastInstallFrame = _frame;
		}
	}

	RGBufferHandle MeshStreamer::PoolHandle(RenderGraph& graph) const
	{
		if (_trackedGraphId != graph.Id())
		{
			_trackedGraphId = graph.Id();
			_poolHandle = graph.ImportBuffer(u8"MeshStreamingPool", _pool, _device.GetBufferDesc(_pool), _poolAccess, kPoolSteadyAccess);
			_residencyHandle = graph.ImportBuffer(u8"MeshStreamingResidency", _residency, _device.GetBufferDesc(_residency),
				_residencyAccess, kResidencySteadyAccess);
			_stampHandle = graph.ImportBuffer(u8"MeshStreamingRequestStamps", _stamps, _device.GetBufferDesc(_stamps),
				_stampAccess, kStampSteadyAccess);
			_poolAccess = kPoolSteadyAccess;
			_residencyAccess = kResidencySteadyAccess;
			_stampAccess = kStampSteadyAccess;
		}
		return _poolHandle;
	}

	RGBufferHandle MeshStreamer::ResidencyHandle(RenderGraph& graph) const
	{
		(void)PoolHandle(graph);
		return _residencyHandle;
	}

	RGBufferHandle MeshStreamer::StampHandle(RenderGraph& graph) const
	{
		(void)PoolHandle(graph);
		return _stampHandle;
	}

	uint32_t MeshStreamer::ResidencySrv() const noexcept
	{
		return _residency.IsValid() ? _device.GetSrvIndex(_residency) : 0xFFFFFFFFu;
	}

	uint32_t MeshStreamer::StampUav() const noexcept
	{
		return _stampUav;
	}

	uint32_t MeshStreamer::FeedbackFrame() const noexcept
	{
		return static_cast<uint32_t>(_frame & 0x7FFFFFFFu) + 1u;
	}

	bool MeshStreamer::FeedbackEnabled() const noexcept
	{
		return IsAvailable() && GCVarMeshStreaming.Get() != 0;
	}

	void MeshStreamer::AddUploadPasses(RenderGraph& graph)
	{
		if (!IsAvailable() || _uploadGraphId == graph.Id())
		{
			return;
		}
		_uploadGraphId = graph.Id();
		if (_installsDecidedFrame != _frame)
		{
			// このフレームの導入 / 追い出し(根の登録 = 同期点の後。BeginFrame の時点ではまだ登録されていない根がある)。
			_installsDecidedFrame = _frame;
			ApplyInstallsAndEvictions();
		}
		const RGBufferHandle pool{ PoolHandle(graph) };
		const RGBufferHandle residency{ ResidencyHandle(graph) };
		const RGBufferHandle stamps{ StampHandle(graph) };
		// Graphics キューに積む(呼び出し側が async スコープの中でも)。
		const RenderGraph::AsyncComputeScope graphicsQueue{ graph, false };

		if (!_copies.empty())
		{
			// ステージング: GPU が読み終えたバッファを使い回す(提出したデバイスのフレームで判定)。
			const uint64_t stagedBytes{ MeshStreamerAlignUp(_staged.size(), 256) };
			const uint64_t now{ _device.FrameCount() };
			uint32_t slot{ 0xFFFFFFFFu };
			for (uint32_t i = 0; i < _stagingRing.size(); ++i)
			{
				if (_stagingCapacity[i] >= stagedBytes && now >= _stagingLastFrame[i] + rhi::MaxFramesInFlight)
				{
					slot = i;
					break;
				}
			}
			if (slot == 0xFFFFFFFFu)
			{
				// 足りない / 使用中: 新しく作る(小さいものは捨てる。捨てた物は RHI の遅延破棄が守る)。
				for (uint32_t i = 0; i < _stagingRing.size(); ++i)
				{
					if (now >= _stagingLastFrame[i] + rhi::MaxFramesInFlight && _stagingCapacity[i] < stagedBytes)
					{
						_device.DestroyBuffer(_stagingRing[i]);
						slot = i;
						break;
					}
				}
				rhi::BufferDesc desc{};
				desc.sizeInBytes = (std::max)(stagedBytes, uint64_t{ 1u << 20 });
				desc.usage = rhi::BufferUsage::CopySrc;
				desc.memory = rhi::MemoryAccess::Upload;
				desc.debugName = u8"MeshStreamingStaging";
				const rhi::BufferHandle buffer{ _device.CreateBuffer(desc) };
				if (slot == 0xFFFFFFFFu)
				{
					slot = static_cast<uint32_t>(_stagingRing.size());
					_stagingRing.push_back(buffer);
					_stagingCapacity.push_back(desc.sizeInBytes);
					_stagingLastFrame.push_back(0);
				}
				else
				{
					_stagingRing[slot] = buffer;
					_stagingCapacity[slot] = desc.sizeInBytes;
				}
			}
			const rhi::BufferHandle staging{ _stagingRing[slot] };
			_stagingLastFrame[slot] = now;
			std::memcpy(_device.GetMappedAddress(staging), _staged.data(), _staged.size());
			const Span<CopyOp> copies{ graph.AllocateFrameArray<CopyOp>(_copies.size()) };
			std::copy(_copies.begin(), _copies.end(), copies.begin());

			struct UploadPassData final
			{
				RGBufferWriteAccess pool{};
				RGBufferWriteAccess residency{};
				RGBufferWriteAccess stamps{};
			};
			graph.AddCopyPass<UploadPassData>(u8"MeshStreamingUpload",
				[&](ComputePassBuilder& builder, UploadPassData& data)
				{
					data.pool = builder.Write(pool, rhi::PipelineAccess::CopyDst);
					data.residency = builder.Write(residency, rhi::PipelineAccess::CopyDst);
					data.stamps = builder.Write(stamps, rhi::PipelineAccess::CopyDst);
				},
				[staging, copies](const RenderGraphRegistry& registry, const UploadPassData& data, rhi::CommandContext& ctx)
				{
					const rhi::BufferHandle targets[3]{ registry.GetBuffer(data.pool), registry.GetBuffer(data.residency),
						registry.GetBuffer(data.stamps) };
					for (const CopyOp& op : copies)
					{
						ctx.CopyBuffer(targets[op.target], op.dstOffset, staging, op.srcOffset, op.size);
					}
				});

			_uploadedBytesLastFrame = _staged.size();
			for (const std::unique_ptr<Entry>& entry : _entries)
			{
				if (entry != nullptr && entry->live && entry->rootStaged && entry->rootUploadFrame == 0)
				{
					entry->rootUploadFrame = _frame;
				}
			}
			_staged.clear();
			_copies.clear();
			_stagedRootBytes = 0;
		}

		// 公開パス: プールと常駐表のバリアをここで確定する(宣言しない読み手 = レガシー描画・リゾルブも以後は整合した内容を見る)。
		// 読むだけのパスはグラフのカリングで消えるので SideEffect で残す(MeshStreaming.md §6.2)。
		struct PublishPassData final
		{
			RGBufferReadAccess pool{};
			RGBufferReadAccess residency{};
		};
		graph.AddComputePass<PublishPassData>(u8"MeshStreamingPublish",
			[&](ComputePassBuilder& builder, PublishPassData& data)
			{
				data.pool = builder.Read(pool, kPoolSteadyAccess);
				data.residency = builder.Read(residency, kResidencySteadyAccess);
				builder.SideEffect();
			},
			[](const RenderGraphRegistry&, const PublishPassData&, rhi::CommandContext&) {});
	}

	MeshStreamingFeedback MeshStreamer::BeginFeedback(RenderGraph& graph)
	{
		MeshStreamingFeedback feedback{};
		if (!FeedbackEnabled() || _policy->GetStats().meshes == 0)
		{
			return feedback;
		}
		feedback.useCapacity = _slotCount;
		feedback.requestCapacity = _config.requestCapacity;
		_lastFeedbackBeginFrame = _frame;
		const auto makeList{ [&](const char8_t* name, const uint32_t capacity)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = MeshStreamerAlignUp(kFeedbackHeaderBytes + uint64_t{ capacity } * kFeedbackRecordBytes, 16);
			desc.usage = rhi::BufferUsage::UnorderedAccess | rhi::BufferUsage::ShaderResource
				| rhi::BufferUsage::CopySrc | rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::GpuOnly;
			return graph.CreateBuffer(name, desc);
		} };
		feedback.useList = makeList(u8"MeshStreamingUseList", feedback.useCapacity);
		feedback.requestList = makeList(u8"MeshStreamingRequestList", feedback.requestCapacity);

		struct ClearPassData final
		{
			RGBufferWriteAccess use{};
			RGBufferWriteAccess request{};
		};
		const RenderGraph::AsyncComputeScope graphicsQueue{ graph, false };
		graph.AddCopyPass<ClearPassData>(u8"MeshStreamingFeedbackClear",
			[&](ComputePassBuilder& builder, ClearPassData& data)
			{
				data.use = builder.Write(feedback.useList, rhi::PipelineAccess::CopyDst);
				data.request = builder.Write(feedback.requestList, rhi::PipelineAccess::CopyDst);
			},
			[zeros = _zeros](const RenderGraphRegistry& registry, const ClearPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(registry.GetBuffer(data.use), 0, zeros, 0, kFeedbackHeaderBytes);
				ctx.CopyBuffer(registry.GetBuffer(data.request), 0, zeros, 0, kFeedbackHeaderBytes);
			});
		return feedback;
	}

	void MeshStreamer::EndFeedback(RenderGraph& graph, const MeshStreamingFeedback& feedback)
	{
		if (!feedback.IsValid())
		{
			return;
		}
		const uint64_t useBytes{ kFeedbackHeaderBytes + uint64_t{ feedback.useCapacity } * kFeedbackRecordBytes };
		const uint64_t requestBytes{ kFeedbackHeaderBytes + uint64_t{ feedback.requestCapacity } * kFeedbackRecordBytes };
		const uint64_t needed{ useBytes + requestBytes };
		ReadbackSlot* slot{ nullptr };
		for (ReadbackSlot& candidate : _readbacks)
		{
			if (!candidate.armed && candidate.capacityBytes >= needed)
			{
				slot = &candidate;
				break;
			}
		}
		if (slot == nullptr && _readbacks.size() < kMaxReadbackSlots)
		{
			rhi::BufferDesc desc{};
			desc.sizeInBytes = needed;
			desc.usage = rhi::BufferUsage::CopyDst;
			desc.memory = rhi::MemoryAccess::Readback;
			desc.debugName = u8"MeshStreamingFeedbackReadback";
			ReadbackSlot created{};
			created.buffer = _device.CreateBuffer(desc);
			created.capacityBytes = needed;
			if (created.buffer.IsValid())
			{
				_readbacks.push_back(created);
				slot = &_readbacks.back();
			}
		}
		if (slot == nullptr)
		{
			// 読み戻しを捨てる = 使用の印が欠ける。次のフレームは常駐ページを全部「使った」とみなす(MeshStreaming.md §7)。
			++_lostFeedbacks;
			_lostFeedbackPending = true;
			return;
		}
		slot->armed = true;
		slot->deviceFrame = _device.FrameCount();
		slot->streamerFrame = _frame;
		slot->useCapacity = feedback.useCapacity;
		slot->requestCapacity = feedback.requestCapacity;

		struct ReadbackPassData final
		{
			RGBufferReadAccess use{};
			RGBufferReadAccess request{};
		};
		const RenderGraph::AsyncComputeScope graphicsQueue{ graph, false };
		graph.AddCopyPass<ReadbackPassData>(u8"MeshStreamingFeedbackReadback",
			[&](ComputePassBuilder& builder, ReadbackPassData& data)
			{
				data.use = builder.Read(feedback.useList, rhi::PipelineAccess::CopySrc);
				data.request = builder.Read(feedback.requestList, rhi::PipelineAccess::CopySrc);
				builder.SideEffect(); // 出力(読み戻しのバッファ)はグラフの外
			},
			[readback = slot->buffer, useBytes, requestBytes](
				const RenderGraphRegistry& registry, const ReadbackPassData& data, rhi::CommandContext& ctx)
			{
				ctx.CopyBuffer(readback, 0, registry.GetBuffer(data.use), 0, useBytes);
				ctx.CopyBuffer(readback, useBytes, registry.GetBuffer(data.request), 0, requestBytes);
			});
	}

	bool MeshStreamer::IsSettled() const
	{
		if (!IsAvailable())
		{
			return true;
		}
		const MeshStreamingPolicy::Stats stats{ _policy->GetStats() };
		if (stats.meshes == 0)
		{
			return true;
		}
		if (_policy->HasPendingWork() || !_copies.empty())
		{
			return false;
		}
		// 要求を出す設定でも、要求を出すビューが最近無い(VisBuffer 無効・ワイヤフレーム = 代用形状だけで描く)なら待つものは無い
		// (根のコピーが済んでいれば描画は揃っている)。
		const bool feedbackActive{ FeedbackEnabled() && _lastFeedbackBeginFrame != 0
			&& _frame <= _lastFeedbackBeginFrame + rhi::MaxFramesInFlight + 1 };
		if (!feedbackActive)
		{
			return true;
		}
		// 最後に導入したフレームより後に描いたフレームの読み戻しを回収している(導入の直後に未収束のまま撮らない)。
		return _feedbackFramesProcessed > 0 && _lastFeedbackFrame > _lastInstallFrame;
	}

	MeshStreamingStats MeshStreamer::GetStats() const
	{
		MeshStreamingStats stats{};
		if (_policy != nullptr)
		{
			stats.policy = _policy->GetStats();
		}
		for (const std::unique_ptr<Entry>& entry : _entries)
		{
			stats.registeredMeshes += (entry != nullptr && entry->live) ? 1u : 0u;
		}
		stats.registrationFailures = _registrationFailures;
		stats.loadFailures = _loadFailures;
		stats.rootBytesUsed = _rootBytesUsed;
		stats.rootBytesCapacity = _pageArenaOffset;
		stats.slotCount = _slotCount;
		stats.requestOverflows = _requestOverflows;
		stats.lostFeedbacks = _lostFeedbacks;
		stats.uploadedBytesLastFrame = _uploadedBytesLastFrame;
		stats.pageBudgetLastFrame = _pageBudgetLastFrame;
		stats.feedbackFramesProcessed = _feedbackFramesProcessed;
		return stats;
	}
}
