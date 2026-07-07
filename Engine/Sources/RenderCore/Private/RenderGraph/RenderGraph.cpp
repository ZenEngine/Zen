#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphProfiler.h>
#include <ZnRhi/Rhi.h>
#include <ZnRhi/RhiGpuProfiling.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <cstring>
#include <ZnCore/Containers/Span.h>

namespace zen
{
	//----------------------------------------------------------------------
	// RenderGraphRegistry
	//----------------------------------------------------------------------

	rhi::TextureHandle RenderGraphRegistry::GetTexture(RGTextureHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._textures.size());
		const rhi::TextureHandle physical{ _renderGraph._textures[handle.index].physical };
		ZEN_ASSERT(physical.IsValid()); // Devirtualize前(Execute外)のアクセス、またはカリングされたリソース。
		return physical;
	}

	rhi::BufferHandle RenderGraphRegistry::GetBuffer(RGBufferHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._buffers.size());
		const rhi::BufferHandle physical{ _renderGraph._buffers[handle.index].physical };
		ZEN_ASSERT(physical.IsValid());
		return physical;
	}

	const rhi::TextureDesc& RenderGraphRegistry::GetTextureDesc(RGTextureHandle handle) const
	{
		ZEN_EXPECTS(handle.index < _renderGraph._textures.size());
		return _renderGraph._textures[handle.index].desc;
	}

	//----------------------------------------------------------------------
	// RenderGraphBuilder
	//----------------------------------------------------------------------

	// version-less 意味論: ハンドルは**リソースの同一性のみ**を表し、Read/Write は宣言時点の最新バージョンへ
	// 自動束縛される(UE RDG と同じ)。線形なフレームでは過去バージョンの内容は取得不能なので、古い version の
	// 指定は「介在する write を知らない」だけであり、機能選択ではない。version はグラフ内部の WAW/RAW 追跡
	// (VersionInfo)にのみ使う。write が返す新ハンドルの連鎖(probe 面コピー等)は従来どおり有効(冗長なだけ)。

	RGTextureHandle RenderGraphBuilder::Read(RGTextureHandle handle, rhi::PipelineAccess access)
	{
		ValidateAccess(access);
		auto& record{ _renderGraph._textures[handle.index] };
		handle.version = record.latestVersion; // 宣言順=データフロー(immediate-mode 構築)なので常に最新へ

		RenderGraph::VersionInfo& version{ record.versions[handle.version] };
		++version.readerCount;
		version.readUnion |= access;

		_pass._textureAccesses.push_back({ handle, access, false });
		return handle;
	}

	RGBufferHandle RenderGraphBuilder::Read(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		ValidateAccess(access);
		auto& record{ _renderGraph._buffers[handle.index] };
		handle.version = record.latestVersion;

		RenderGraph::VersionInfo& version{ record.versions[handle.version] };
		++version.readerCount;
		version.readUnion |= access;

		_pass._bufferAccesses.push_back({ handle, access, false });
		return handle;
	}

	RGTextureHandle RenderGraphBuilder::Write(RGTextureHandle handle, rhi::PipelineAccess access)
	{
		ValidateAccess(access);
		auto& record{ _renderGraph._textures[handle.index] };
		handle.version = record.latestVersion; // WAW は宣言順で連鎖(最新版の上に積む)

		// Read-Modify-Write: 直前バージョンの生産者をカリングから保護する。
		++record.versions[handle.version].readerCount;

		++record.latestVersion;
		RenderGraph::VersionInfo newVersion{};
		newVersion.producerPassIndex = _passIndex;
		record.versions.push_back(newVersion);

		// インポートリソースへの書き込みは外部から観測されるため、サイドエフェクト扱い。
		if (record.imported)
		{
			_pass._hasSideEffect = true;
		}

		const RGTextureHandle newHandle{ .index = handle.index, .version = record.latestVersion };
		_pass._textureAccesses.push_back({ newHandle, access, true });
		return newHandle;
	}

	RGBufferHandle RenderGraphBuilder::Write(RGBufferHandle handle, rhi::PipelineAccess access)
	{
		ValidateAccess(access);
		auto& record{ _renderGraph._buffers[handle.index] };
		handle.version = record.latestVersion; // WAW は宣言順で連鎖(最新版の上に積む)

		++record.versions[handle.version].readerCount;

		++record.latestVersion;
		RenderGraph::VersionInfo newVersion{};
		newVersion.producerPassIndex = _passIndex;
		record.versions.push_back(newVersion);

		if (record.imported)
		{
			_pass._hasSideEffect = true;
		}

		const RGBufferHandle newHandle{ .index = handle.index, .version = record.latestVersion };
		_pass._bufferAccesses.push_back({ newHandle, access, true });
		return newHandle;
	}

	RGTextureHandle RenderGraphBuilder::UseColorTarget(RGTextureHandle handle, rhi::RenderTargetAction action, const LinearColor& clearColor, uint8_t mipLevel)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(_pass._numColorAttachments < rhi::MaxColorAttachments);

		const RGTextureHandle newHandle{ Write(handle, rhi::PipelineAccess::Rtv) };
		_pass._colorAttachments[_pass._numColorAttachments++] = RenderGraphPass::ColorAttachment
		{
			.texture = newHandle,
			.mipLevel = mipLevel,
			.action = action,
			.clearColor = clearColor
		};
		return newHandle;
	}

	RGTextureHandle RenderGraphBuilder::UseDepthTarget(RGTextureHandle handle, rhi::DepthStencilTargetAction action, float clearDepth, bool readOnly)
	{
		ZEN_EXPECTS(_pass._type == RGPassType::Raster);
		ZEN_EXPECTS(!_pass._depthAttachment.texture.IsValid());

		// 読み取り専用はクリア(=書き込み)と両立しない(実行側 CommandContext でも検査される)。
		ZEN_EXPECTS(!readOnly || (action != rhi::DepthStencilTargetAction::Clear_Store
			&& action != rhi::DepthStencilTargetAction::Clear_DontStore));

		const RGTextureHandle resultHandle{ readOnly
			? Read(handle, rhi::PipelineAccess::DsvRead)
			: Write(handle, rhi::PipelineAccess::DsvWrite) };

		_pass._depthAttachment = RenderGraphPass::DepthAttachment
		{
			.texture = resultHandle,
			.action = action,
			.clearDepth = clearDepth,
			.readOnly = readOnly
		};
		return resultHandle;
	}

	//----------------------------------------------------------------------
	// RenderGraph: リソース宣言
	//----------------------------------------------------------------------

	RenderGraph::RenderGraph(rhi::Device& device, RenderGraphResourcePool& pool, RenderGraphProfiler* profiler)
		: _device{ device }
		, _pool{ pool }
		, _profiler{ profiler }
	{
	}

	RGTextureHandle RenderGraph::CreateTexture(const char8_t* name, const rhi::TextureDesc& desc)
	{
		const uint16_t index{ static_cast<uint16_t>(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.versions.emplace_back(); // バージョン0 = 初期状態(未定義の内容)。
		return RGTextureHandle{ .index = index, .version = 0 };
	}

	RGTextureHandle RenderGraph::ImportTexture(const char8_t* name, rhi::TextureHandle texture, const rhi::TextureDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(texture.IsValid());
		const uint16_t index{ static_cast<uint16_t>(_textures.size()) };
		TextureRecord& record{ _textures.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = texture;
		record.state.currentAccess = currentAccess;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		record.versions.emplace_back();
		return RGTextureHandle{ .index = index, .version = 0 };
	}

	RGBufferHandle RenderGraph::CreateBuffer(const char8_t* name, const rhi::BufferDesc& desc)
	{
		const uint16_t index{ static_cast<uint16_t>(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index, .version = 0 };
	}

	RGBufferHandle RenderGraph::ImportBuffer(const char8_t* name, rhi::BufferHandle buffer, const rhi::BufferDesc& desc,
		rhi::PipelineAccess currentAccess, rhi::PipelineAccess finalAccess)
	{
		ZEN_EXPECTS(buffer.IsValid());
		const uint16_t index{ static_cast<uint16_t>(_buffers.size()) };
		BufferRecord& record{ _buffers.emplace_back(_allocator) };
		record.name = name;
		record.desc = desc;
		record.physical = buffer;
		record.state.currentAccess = currentAccess;
		record.importedFinalAccess = finalAccess;
		record.imported = true;
		record.versions.emplace_back();
		return RGBufferHandle{ .index = index, .version = 0 };
	}

	//----------------------------------------------------------------------
	// RenderGraph: コンパイル
	//----------------------------------------------------------------------

	void RenderGraph::Compile()
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::Compile");
		ZEN_EXPECTS(!_compiled);
		CullPasses();
		ComputeLastUses();
		BuildBatches();
		CompileBarriers();
		CompileEpilogue();
		_compiled = true;
	}

	void RenderGraph::CullPasses()
	{
		// 生産者は常に消費者より前にあるため、逆順の1スイープで推移的なカリングが完了する。
		for (size_t i{ _passes.size() }; i-- > 0;)
		{
			RenderGraphPass& pass{ *_passes[i] };

			bool alive{ pass._hasSideEffect };
			if (!alive)
			{
				for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
				{
					if (access.write && _textures[access.handle.index].versions[access.handle.version].readerCount > 0)
					{
						alive = true;
						break;
					}
				}
			}
			if (!alive)
			{
				for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
				{
					if (access.write && _buffers[access.handle.index].versions[access.handle.version].readerCount > 0)
					{
						alive = true;
						break;
					}
				}
			}

			if (alive)
			{
				continue;
			}

			pass._culled = true;

			// このパスの読み取り(Writeの暗黙RMW読み取りは1つ前のバージョン)を取り消す。
			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				const uint16_t readVersion{ static_cast<uint16_t>(access.write ? access.handle.version - 1 : access.handle.version) };
				--_textures[access.handle.index].versions[readVersion].readerCount;
			}
			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				const uint16_t readVersion{ static_cast<uint16_t>(access.write ? access.handle.version - 1 : access.handle.version) };
				--_buffers[access.handle.index].versions[readVersion].readerCount;
			}
		}
	}

	void RenderGraph::ComputeLastUses()
	{
		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			const RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}
			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				ResourceTrackingState& state{ _textures[access.handle.index].state };
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					state.firstUsePassIndex = passIndex;
				}
				state.lastUsePassIndex = passIndex;
			}
			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				ResourceTrackingState& state{ _buffers[access.handle.index].state };
				if (state.firstUsePassIndex == InvalidIndex16)
				{
					state.firstUsePassIndex = passIndex;
				}
				state.lastUsePassIndex = passIndex;
			}
		}
	}

	void RenderGraph::BuildBatches()
	{
		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}

			const rhi::CommandQueueType queue{ pass._asyncCompute ? rhi::CommandQueueType::Compute : rhi::CommandQueueType::Graphics };
			if (_batches.empty() || _batches.back().queue != queue)
			{
				Batch& batch{ _batches.emplace_back(_allocator) };
				batch.queue = queue;
			}
			_batches.back().passIndices.push_back(passIndex);
			pass._batchIndex = static_cast<uint16_t>(_batches.size() - 1);
		}
	}

	void RenderGraph::AddWaitEdge(uint16_t batchIndex, uint16_t waitOnBatchIndex)
	{
		if (batchIndex == waitOnBatchIndex)
		{
			return;
		}
		ZEN_ASSERT(waitOnBatchIndex < batchIndex);
		std::pmr::vector<uint16_t>& waits{ _batches[batchIndex].waitBatches };
		if (std::find(waits.begin(), waits.end(), waitOnBatchIndex) == waits.end())
		{
			waits.push_back(waitOnBatchIndex);
		}
	}

	void RenderGraph::AddGlobalTransition(RenderGraphPass& pass, rhi::PipelineAccess before, rhi::PipelineAccess after)
	{
		if (before == rhi::PipelineAccess::Undefined)
		{
			// 同期すべき先行アクセスが存在しない(新規リソースの最初の使用)。
			return;
		}
		pass._compiledGlobalBarrier.before |= before;
		pass._compiledGlobalBarrier.after |= after;
		pass._hasGlobalBarrier = true;
	}

	void RenderGraph::CompileBarriers()
	{
		// 非同期パスのハンドオフ先となる、直近のグラフィックスバッチ。
		uint16_t lastGraphicsBatch{ InvalidIndex16 };

		for (uint16_t passIndex{ 0 }; passIndex < _passes.size(); ++passIndex)
		{
			RenderGraphPass& pass{ *_passes[passIndex] };
			if (pass._culled)
			{
				continue;
			}

			const uint16_t batchIndex{ pass._batchIndex };
			const bool isComputeQueue{ _batches[batchIndex].queue == rhi::CommandQueueType::Compute };
			if (!isComputeQueue)
			{
				lastGraphicsBatch = batchIndex;
			}

			//------------------------------------------------------------------
			// テクスチャ
			//------------------------------------------------------------------

			const auto emitTextureTransition = [&](TextureRecord& record, rhi::PipelineAccess target, bool crossQueue, bool discard)
			{
				const rhi::PipelineAccess before{ record.state.currentAccess };
				const bool layoutChanged{ discard || rhi::GetTextureLayoutClass(before) != rhi::GetTextureLayoutClass(target) };

				if (!layoutChanged)
				{
					// クロスキューの依存はフェンスが同期と可視性を保証するため、バリアは不要。
					if (!crossQueue)
					{
						AddGlobalTransition(pass, before, target);
					}
					return;
				}

				const rhi::TextureBarrier barrier{ .texture = record.physical, .before = before, .after = target, .discard = discard };

				if (isComputeQueue && (!rhi::IsComputeQueueCompatible(before) || !rhi::IsComputeQueueCompatible(target)))
				{
					// コンピュートキューで扱えない遷移は、直前のグラフィックスバッチ末尾で行っておく。
					// (エイリアスの遷移元が未追跡のケースを含むため、ハンドオフ先への待機も張る)
					const uint16_t handoffBatch{ (record.state.lastBatchIndex != InvalidIndex16 && _batches[record.state.lastBatchIndex].queue == rhi::CommandQueueType::Graphics)
						? record.state.lastBatchIndex
						: lastGraphicsBatch };
					ZEN_ASSERT(handoffBatch != InvalidIndex16);
					_batches[handoffBatch].handoffTextureBarriers.push_back(barrier);
					AddWaitEdge(batchIndex, handoffBatch);
				}
				else if (!crossQueue && !discard
					&& record.state.lastTouchPassIndex != InvalidIndex16
					&& record.state.lastBatchIndex == batchIndex
					&& static_cast<uint16_t>(passIndex - record.state.lastTouchPassIndex) > 1)
				{
					// 同一バッチ内で1パス以上離れた遷移はSplit Barrierにして、間のパスとバリアを重ねる。
					_passes[record.state.lastTouchPassIndex]->_splitBeginTextureBarriers.push_back(barrier);
					pass._splitEndTextureBarriers.push_back(barrier);
				}
				else
				{
					pass._compiledTextureBarriers.push_back(barrier);
				}
			};

			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.handle.index] };

				// 最初の使用ならヒープから物理リソースを取得する(Devirtualize)。
				if (!record.physical.IsValid() && !record.imported)
				{
					const RenderGraphResourcePool::TransientTexture acquired{ _pool.AcquireTexture(record.desc, record.name) };
					record.physical = acquired.handle;
					record.acquiredFromPool = true;
					record.poolAllocationId = acquired.allocationId;
					record.placement = PlacementInfo
					{
						.heapIndex = acquired.heapIndex,
						.offsetInBytes = acquired.offsetInBytes,
						.sizeInBytes = acquired.sizeInBytes,
						.valid = true
					};
					// エイリアス元のアクセスを遷移元として、最初の使用時にdiscardで有効化する。
					record.state.currentAccess = acquired.aliasingBefore;
					record.state.pendingDiscard = true;
				}
				const bool discard{ record.state.pendingDiscard };

				// クロスキュー依存ならGPU待機を挿入する。
				bool crossQueue{ false };
				if (record.state.lastBatchIndex != InvalidIndex16 && record.state.lastBatchIndex != batchIndex
					&& _batches[record.state.lastBatchIndex].queue != _batches[batchIndex].queue)
				{
					AddWaitEdge(batchIndex, record.state.lastBatchIndex);
					crossQueue = true;
				}

				if (access.write)
				{
					const rhi::PipelineAccess target{ access.access };
					// ラスタ出力同士(RTV/DSV)はハードウェアが順序を保証するため、同一アクセスの連続書き込みにバリアは不要。
					const bool orderedByRop{ !discard && !crossQueue && record.state.currentAccess == target
						&& (target == rhi::PipelineAccess::Rtv || target == rhi::PipelineAccess::DsvWrite) };
					if (!orderedByRop)
					{
						emitTextureTransition(record, target, crossQueue, discard);
					}
					record.state.currentAccess = target;
					record.state.accessUnion |= target;
					record.state.pendingDiscard = false;
				}
				else
				{
					// 読み取りは「このバージョンを読む全パスの和集合」へ最初の読み取りで一括遷移する。
					VersionInfo& version{ record.versions[access.handle.version] };
					if (!version.readTransitionDone)
					{
						if (discard || record.state.currentAccess != version.readUnion)
						{
							emitTextureTransition(record, version.readUnion, crossQueue, discard);
						}
						record.state.currentAccess = version.readUnion;
						record.state.accessUnion |= version.readUnion;
						record.state.pendingDiscard = false;
						version.readTransitionDone = true;
					}
				}

				record.state.lastTouchPassIndex = passIndex;
				record.state.lastBatchIndex = batchIndex;
			}

			//------------------------------------------------------------------
			// バッファ(レイアウトがないため、同一キュー内はグローバルバリアのみ)
			//------------------------------------------------------------------

			const auto emitBufferTransition = [&](rhi::PipelineAccess before, rhi::PipelineAccess after, bool crossQueue, uint16_t lastBatch)
			{
				if (crossQueue)
				{
					// フェンスが同期と可視性を保証する。
					return;
				}
				if (isComputeQueue && before != rhi::PipelineAccess::Undefined && !rhi::IsComputeQueueCompatible(before))
				{
					// グラフィックス専用の遷移元 → 直前のグラフィックスバッチ末尾でグローバルバリア。
					const uint16_t handoffBatch{ (lastBatch != InvalidIndex16 && _batches[lastBatch].queue == rhi::CommandQueueType::Graphics)
						? lastBatch
						: lastGraphicsBatch };
					ZEN_ASSERT(handoffBatch != InvalidIndex16);
					Batch& batch{ _batches[handoffBatch] };
					batch.handoffGlobalBarrier.before |= before;
					batch.handoffGlobalBarrier.after |= after;
					batch.hasHandoffGlobalBarrier = true;
					AddWaitEdge(batchIndex, handoffBatch);
					return;
				}
				AddGlobalTransition(pass, before, after);
			};

			for (const RenderGraphPass::BufferAccess& access : pass._bufferAccesses)
			{
				BufferRecord& record{ _buffers[access.handle.index] };

				if (!record.physical.IsValid() && !record.imported)
				{
					const RenderGraphResourcePool::AcquiredBuffer acquired{ _pool.AcquireBuffer(record.desc, record.name) };
					record.physical = acquired.handle;
					record.acquiredFromPool = true;
					record.state.currentAccess = acquired.lastAccess;
				}

				bool crossQueue{ false };
				if (record.state.lastBatchIndex != InvalidIndex16 && record.state.lastBatchIndex != batchIndex
					&& _batches[record.state.lastBatchIndex].queue != _batches[batchIndex].queue)
				{
					AddWaitEdge(batchIndex, record.state.lastBatchIndex);
					crossQueue = true;
				}

				if (access.write)
				{
					emitBufferTransition(record.state.currentAccess, access.access, crossQueue, record.state.lastBatchIndex);
					record.state.currentAccess = access.access;
					record.state.accessUnion |= access.access;
				}
				else
				{
					VersionInfo& version{ record.versions[access.handle.version] };
					if (!version.readTransitionDone)
					{
						if (record.state.currentAccess != version.readUnion)
						{
							emitBufferTransition(record.state.currentAccess, version.readUnion, crossQueue, record.state.lastBatchIndex);
						}
						record.state.currentAccess = version.readUnion;
						record.state.accessUnion |= version.readUnion;
						version.readTransitionDone = true;
					}
				}

				record.state.lastTouchPassIndex = passIndex;
				record.state.lastBatchIndex = batchIndex;
			}

			//------------------------------------------------------------------
			// このパスが最後の使用となるトランジェントテクスチャのメモリを解放する。
			// 以降のパスのトランジェントが同じメモリにエイリアスできる。
			//------------------------------------------------------------------

			for (const RenderGraphPass::TextureAccess& access : pass._textureAccesses)
			{
				TextureRecord& record{ _textures[access.handle.index] };
				if (record.acquiredFromPool
					&& record.poolAllocationId != 0xFFFFFFFFu
					&& record.state.lastUsePassIndex == passIndex)
				{
					_pool.ReleaseTexture(record.poolAllocationId, record.state.accessUnion);
					record.poolAllocationId = 0xFFFFFFFFu;
				}
			}
		}
	}

	void RenderGraph::CompileEpilogue()
	{
		// インポートリソースを宣言されたfinalAccessへ遷移させる終端バリア。
		for (TextureRecord& record : _textures)
		{
			if (!record.imported
				|| record.importedFinalAccess == rhi::PipelineAccess::Undefined
				|| record.state.currentAccess == record.importedFinalAccess)
			{
				continue;
			}

			if (rhi::GetTextureLayoutClass(record.state.currentAccess) != rhi::GetTextureLayoutClass(record.importedFinalAccess))
			{
				_epilogueTextureBarriers.push_back(rhi::TextureBarrier
					{
						.texture = record.physical,
						.before = record.state.currentAccess,
						.after = record.importedFinalAccess
					});
			}
			else if (record.state.currentAccess != rhi::PipelineAccess::Undefined)
			{
				_epilogueGlobalBarrier.before |= record.state.currentAccess;
				_epilogueGlobalBarrier.after |= record.importedFinalAccess;
				_hasEpilogueGlobalBarrier = true;
			}
			record.state.currentAccess = record.importedFinalAccess;
		}

		for (BufferRecord& record : _buffers)
		{
			if (!record.imported
				|| record.importedFinalAccess == rhi::PipelineAccess::Undefined
				|| record.state.currentAccess == record.importedFinalAccess
				|| record.state.currentAccess == rhi::PipelineAccess::Undefined)
			{
				continue;
			}
			_epilogueGlobalBarrier.before |= record.state.currentAccess;
			_epilogueGlobalBarrier.after |= record.importedFinalAccess;
			_hasEpilogueGlobalBarrier = true;
			record.state.currentAccess = record.importedFinalAccess;
		}
	}

	//----------------------------------------------------------------------
	// RenderGraph: 実行
	//----------------------------------------------------------------------

	rhi::SyncPoint RenderGraph::Execute()
	{
		ZEN_PROFILE_ZONE_NAMED("RenderGraph::Execute");
		ZEN_EXPECTS(_compiled);

		rhi::SyncPoint lastGraphicsSync{};
		uint16_t lastComputeBatch{ InvalidIndex16 };

		for (uint16_t batchIndex{ 0 }; batchIndex < _batches.size(); ++batchIndex)
		{
			Batch& batch{ _batches[batchIndex] };
			rhi::CommandQueue& queue{ _device.GetQueue(batch.queue) };

			// 依存するバッチをGPU側で待機する(サブミットより先に積む)。
			for (const uint16_t waitBatch : batch.waitBatches)
			{
				ZEN_ASSERT(waitBatch < batchIndex);
				queue.WaitGpu(_batches[waitBatch].syncPoint);
			}

			rhi::CommandContext* commandContext{ _device.AcquireContext(batch.queue) };

			for (const uint16_t passIndex : batch.passIndices)
			{
				ExecutePass(*_passes[passIndex], *commandContext);
			}

			// 後続の非同期バッチへの引き渡し遷移(このバッチのSignal前に完了する)。
			if (!batch.handoffTextureBarriers.empty())
			{
				commandContext->TextureLayoutBarrier(Span{ batch.handoffTextureBarriers.data(), batch.handoffTextureBarriers.size() });
			}
			if (batch.hasHandoffGlobalBarrier)
			{
				commandContext->Barrier(batch.handoffGlobalBarrier);
			}

			rhi::CommandContext* contexts[]{ commandContext };
			{
				ZEN_PROFILE_ZONE_NAMED("Queue::Submit");
				batch.syncPoint = queue.Submit(contexts);
			}

			if (batch.queue == rhi::CommandQueueType::Graphics)
			{
				lastGraphicsSync = batch.syncPoint;
			}
			else
			{
				lastComputeBatch = batchIndex;
			}
		}

		rhi::CommandQueue& graphicsQueue{ _device.GetQueue(rhi::CommandQueueType::Graphics) };
		const bool needsJoin{ lastComputeBatch != InvalidIndex16 };

		// プロファイラ有効時はタイムスタンプの解決のために最終サブミットが常に必要。
		const bool needsFinalSubmission{ !_epilogueTextureBarriers.empty() || _hasEpilogueGlobalBarrier || _profiler != nullptr };

		if (needsFinalSubmission)
		{
			// エピローグはグラフィックスキューの最終サブミットとして発行する。
			// コンピュートバッチがあればここでジョインする(エピローグ対象がコンピュートで使われた場合に必要)。
			if (needsJoin)
			{
				graphicsQueue.WaitGpu(_batches[lastComputeBatch].syncPoint);
			}

			rhi::CommandContext* commandContext{ _device.AcquireContext(rhi::CommandQueueType::Graphics) };
			if (!_epilogueTextureBarriers.empty())
			{
				commandContext->TextureLayoutBarrier(Span{ _epilogueTextureBarriers.data(), _epilogueTextureBarriers.size() });
			}
			if (_hasEpilogueGlobalBarrier)
			{
				commandContext->Barrier(_epilogueGlobalBarrier);
			}
			if (_profiler)
			{
				// このフレームに書かれた全タイムスタンプをReadbackバッファへ解決する。
				// (コンピュートキューのものもジョイン待ちにより読み取り可能)
				_device.ResolveTimestamps(*commandContext);
			}

			rhi::CommandContext* contexts[]{ commandContext };
			{
				ZEN_PROFILE_ZONE_NAMED("Queue::Submit(Graphics)");
				lastGraphicsSync = graphicsQueue.Submit(contexts);
			}
		}
		else if (needsJoin)
		{
			// フレームジョイン: 以降のグラフィックス投入(次フレームを含む)がコンピュート完了後になる。
			// これによりフレームを跨ぐメモリエイリアスもグラフィックスタイムライン上で安全になる。
			graphicsQueue.WaitGpu(_batches[lastComputeBatch].syncPoint);
		}

		ReleaseTransients();
		return lastGraphicsSync;
	}

	void RenderGraph::ExecutePass(RenderGraphPass& pass, rhi::CommandContext& commandContext)
	{
		// CPUゾーン(パス名で命名)。GPU側は BeginEvent/EndEvent(下)でPIX/Tracyに出る。
		[[maybe_unused]] const char* zoneName{ pass._name ? AsChar(pass._name) : "<unnamed pass>" };
		ZEN_PROFILE_ZONE();
		ZEN_PROFILE_ZONE_NAME(zoneName, std::strlen(zoneName));

		// パス境界のGPUタイムスタンプ(バリアのコストもパスに含めて計測する)。
		uint32_t beginTimestamp{ 0 };
		if (_profiler)
		{
			beginTimestamp = _device.AllocateTimestamp();
			commandContext.WriteTimestamp(beginTimestamp);
		}

		if (!pass._splitEndTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrierEnd(Span{ pass._splitEndTextureBarriers.data(), pass._splitEndTextureBarriers.size() });
		}
		if (!pass._compiledTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrier(Span{ pass._compiledTextureBarriers.data(), pass._compiledTextureBarriers.size() });
		}
		if (pass._hasGlobalBarrier)
		{
			commandContext.Barrier(pass._compiledGlobalBarrier);
		}

		// PIXの区間名 兼 TracyのGPUゾーン(パス粒度)。実行時に選ばれたバックエンドへ落ちる(排他)。
		// BeginRendering〜EndRenderingを内側に含めるため、TracyのResolveQueryDataはレンダーパス外で走る。
		{
			ZEN_GPU_EVENT(commandContext, pass._name);

			if (pass._type == RGPassType::Raster)
			{
				rhi::RenderingInfo renderingInfo{};
				renderingInfo.numColorAttachments = pass._numColorAttachments;
				for (uint32_t i{ 0 }; i < pass._numColorAttachments; ++i)
				{
					const RenderGraphPass::ColorAttachment& attachment{ pass._colorAttachments[i] };
					renderingInfo.colorAttachments[i] = rhi::RenderingInfo::ColorAttachment
					{
						.texture = _textures[attachment.texture.index].physical,
						.mipLevel = attachment.mipLevel,
						.action = attachment.action,
						.clearColor = attachment.clearColor
					};
				}
				if (pass._depthAttachment.texture.IsValid())
				{
					renderingInfo.depthStencil = rhi::RenderingInfo::DepthStencilAttachment
					{
						.texture = _textures[pass._depthAttachment.texture.index].physical,
						.depthAction = pass._depthAttachment.action,
						.clearDepth = pass._depthAttachment.clearDepth,
						.clearStencil = pass._depthAttachment.clearStencil,
						.readOnly = pass._depthAttachment.readOnly
					};
				}

				commandContext.BeginRendering(renderingInfo);
				RenderGraphRegistry registry{ *this };
				pass._executor->Execute(registry, commandContext);
				commandContext.EndRendering();
			}
			else
			{
				RenderGraphRegistry registry{ *this };
				pass._executor->Execute(registry, commandContext);
			}
		}

		// 遷移先パスから遠い遷移は、ここでSplit Barrierを開始しておく。
		if (!pass._splitBeginTextureBarriers.empty())
		{
			commandContext.TextureLayoutBarrierBegin(Span{ pass._splitBeginTextureBarriers.data(), pass._splitBeginTextureBarriers.size() });
		}

		if (_profiler)
		{
			const uint32_t endTimestamp{ _device.AllocateTimestamp() };
			commandContext.WriteTimestamp(endTimestamp);
			_profiler->RecordPassRange(pass._name,
				pass._asyncCompute ? rhi::CommandQueueType::Compute : rhi::CommandQueueType::Graphics,
				beginTimestamp, endTimestamp);
		}
	}

	void RenderGraph::ReleaseTransients()
	{
		// テクスチャのメモリはCompile中に(最後の使用パスの時点で)解放済み。ここではバッファのみ。
		for (BufferRecord& record : _buffers)
		{
			if (record.acquiredFromPool)
			{
				_pool.ReleaseBuffer(record.physical, record.state.currentAccess);
				record.acquiredFromPool = false;
			}
		}
	}
}
