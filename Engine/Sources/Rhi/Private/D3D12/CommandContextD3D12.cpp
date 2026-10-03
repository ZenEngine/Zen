#include <ZnRhi/D3D12/CommandContextD3D12.h>
#include <ZnCore/Containers/Span.h>
#include <ZnRhi/D3D12/CommandQueueD3D12.h>
#include <ZnRhi/D3D12/DeviceD3D12.h>
#include "ConvertersD3D12.h"
#include <ZnCore/Strings/StringCast.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/NarrowCast.h>
#include <ZnCore/Strings/String.h>
#include <algorithm>
#include <atomic>
#include <cstdio>
#include <cstring>
#include <vector>

#if defined(USE_PIX)
#include <pix3.h>
#endif

namespace zen::rhi
{
	CommandContextD3D12::CommandContextD3D12(DeviceD3D12& device, CommandQueueType queueType)
		: _device{ device }
		, _queueType{ queueType }
	{
		device.GetD3D12Device()->CreateCommandList1(
			0,
			ToD3D12CommandListType(queueType),
			D3D12_COMMAND_LIST_FLAG_NONE,
			IID_PPV_ARGS(_commandList.GetInitAddress()));

		// DREDのブレッドクラムで識別できるように一意な名前を付けておく。
		static std::atomic<uint32_t> s_contextCounter{ 0 };
		const char* queueName{ queueType == CommandQueueType::Compute ? "Compute" : (queueType == CommandQueueType::Copy ? "Copy" : "Graphics") };
		char name[64];
		std::snprintf(name, sizeof(name), "CommandList.%s.%u", queueName, s_contextCounter.fetch_add(1, std::memory_order::relaxed));
		const TStringCast<char8_t> utf8Name{ StrCast<char8_t>(name) };
		d3d12::SetDebugObjectName(_commandList.Get(), utf8Name.Get());
	}

	void CommandContextD3D12::Open(CommandAllocatorD3D12* allocator)
	{
		ZEN_EXPECTS(!_isOpen);
		_allocator = allocator;
		_commandList->Reset(allocator->GetD3D12CommandAllocator(), nullptr);
		_isOpen = true;
		_currentPipelineIsCompute = false;

		if (_queueType == CommandQueueType::Copy)
		{
			return;
		}

		// bindlessヒープとグローバルルートシグネチャはコンテキストの生存期間中ずっと固定。
		ID3D12DescriptorHeap* heaps[]
		{
			_device.GetBindlessResourceHeap().GetHeap(),
			_device.GetBindlessSamplerHeap().GetHeap()
		};
		_commandList->SetDescriptorHeaps(2, heaps);

		_commandList->SetComputeRootSignature(_device.GetGlobalRootSignature());
		if (_queueType == CommandQueueType::Graphics)
		{
			_commandList->SetGraphicsRootSignature(_device.GetGlobalRootSignature());
		}
	}

	CommandAllocatorD3D12* CommandContextD3D12::CloseAndDetachAllocator()
	{
		ZEN_EXPECTS(_isOpen);
		_commandList->Close();
		_isOpen = false;

		CommandAllocatorD3D12* allocator{ _allocator };
		_allocator = nullptr;
		return allocator;
	}

	void CommandContextD3D12::RestoreGlobalBindings()
	{
		ZEN_EXPECTS(_isOpen);
		if (_queueType == CommandQueueType::Copy)
		{
			return;
		}
		ID3D12DescriptorHeap* heaps[]
		{
			_device.GetBindlessResourceHeap().GetHeap(),
			_device.GetBindlessSamplerHeap().GetHeap()
		};
		_commandList->SetDescriptorHeaps(2, heaps);
		_commandList->SetComputeRootSignature(_device.GetGlobalRootSignature());
		if (_queueType == CommandQueueType::Graphics)
		{
			_commandList->SetGraphicsRootSignature(_device.GetGlobalRootSignature());
		}
		_currentPipelineIsCompute = false; // PSO は外部が差し替えた。次の SetPipeline が張り直す
	}

	void CommandContextD3D12::SetPipeline(PipelineHandle pipeline)
	{
		const PipelineSlotD3D12& slot{ _device.GetPipelineSlot(pipeline) };
		_commandList->SetPipelineState(slot.pipelineState.Get());
		_currentPipelineIsCompute = (slot.kind == PipelineKind::Compute);
		// メッシュ PSO には IA が無い(トポロジはメッシュシェーダが宣言する)ので、ここで設定してはならない。
		if (slot.kind == PipelineKind::Graphics)
		{
			_commandList->IASetPrimitiveTopology(slot.topology);
		}
	}

	void CommandContextD3D12::SetPushConstants(const void* data, uint32_t sizeInDwords, uint32_t offsetInDwords)
	{
		ZEN_EXPECTS(offsetInDwords + sizeInDwords <= _device.GetPushConstantDwords());
		if (_currentPipelineIsCompute)
		{
			_commandList->SetComputeRoot32BitConstants(0, sizeInDwords, data, offsetInDwords);
		}
		else
		{
			_commandList->SetGraphicsRoot32BitConstants(0, sizeInDwords, data, offsetInDwords);
		}
	}

	void CommandContextD3D12::SetRootConstantBuffer(uint32_t slot, GpuVirtualAddress va)
	{
		ZEN_EXPECTS(slot < _device.GetRootCbvCount());
		const UINT rootParameterIndex{ 1 + slot };
		_commandList->SetComputeRootConstantBufferView(rootParameterIndex, va);
		if (_queueType == CommandQueueType::Graphics)
		{
			_commandList->SetGraphicsRootConstantBufferView(rootParameterIndex, va);
		}
	}

	void CommandContextD3D12::BeginRendering(const RenderingInfo& info)
	{
		ZEN_EXPECTS(_queueType == CommandQueueType::Graphics);

		D3D12_CPU_DESCRIPTOR_HANDLE rtvHandles[MaxColorAttachments]{};
		uint32_t width{ 0 };
		uint32_t height{ 0 };

		const uint32_t numColors{ (std::min)(info.numColorAttachments, MaxColorAttachments) };
		for (uint32_t i{ 0 }; i < numColors; ++i)
		{
			const RenderingInfo::ColorAttachment& attachment{ info.colorAttachments[i] };
			const TextureSlotD3D12& slot{ _device.GetTextureSlot(attachment.texture) };
			ZEN_EXPECTS(attachment.mipLevel < slot.rtvs.size());

			// mip + slice 範囲の RTV(既定=全 slice は生成済みの per-mip RTV。cube 面は slice 指定)。
			rtvHandles[i] = _device.GetRtvDescriptor(attachment.texture, attachment.mipLevel,
				attachment.firstSlice, attachment.sliceCount).handle;
			width = (std::max)(1u, slot.desc.width >> attachment.mipLevel);
			height = (std::max)(1u, slot.desc.height >> attachment.mipLevel);

			switch (attachment.action)
			{
			case RenderTargetAction::Clear_Store:
			case RenderTargetAction::Clear_DontStore:
			case RenderTargetAction::Clear_Resolve:
			{
				const float clearColor[4]
				{
					attachment.clearColor.GetR(),
					attachment.clearColor.GetG(),
					attachment.clearColor.GetB(),
					attachment.clearColor.GetA()
				};
				_commandList->ClearRenderTargetView(rtvHandles[i], clearColor, 0, nullptr);
				break;
			}
			default:
				break;
			}
		}

		const D3D12_CPU_DESCRIPTOR_HANDLE* dsvHandle{ nullptr };
		D3D12_CPU_DESCRIPTOR_HANDLE dsv{};
		if (info.depthStencil.texture.IsValid())
		{
			const TextureSlotD3D12& slot{ _device.GetTextureSlot(info.depthStencil.texture) };
			const auto isClear = [](DepthStencilTargetAction action)
			{
				return action == DepthStencilTargetAction::Clear_Store || action == DepthStencilTargetAction::Clear_DontStore;
			};
			// ステンシルの load/store はステンシルを持つフォーマットでだけ意味を持つ(それ以外は無視)。
			const bool hasStencil{ IsStencilFormat(slot.desc.format) };
			const bool clearDepth{ isClear(info.depthStencil.depthAction) };
			const bool clearStencil{ hasStencil && isClear(info.depthStencil.stencilAction) };

			if (info.depthStencil.readOnly)
			{
				// 読み取り専用 DSV(READ_ONLY_DEPTH [+ READ_ONLY_STENCIL])。DEPTH_STENCIL_READ レイアウトと整合する。
				// クリアは書き込みなので readOnly と両立しない(呼び出し側の宣言ミス)。
				ZEN_EXPECTS(!clearDepth && !clearStencil);
				ZEN_EXPECTS(!slot.readOnlyDsvs.empty());
			}
			else
			{
				ZEN_EXPECTS(!slot.dsvs.empty());
			}
			// mip + slice 範囲の DSV(既定=全 slice は生成済みの per-mip DSV)。
			dsv = _device.GetDsvDescriptor(info.depthStencil.texture, info.depthStencil.mipLevel,
				info.depthStencil.firstSlice, info.depthStencil.sliceCount, info.depthStencil.readOnly).handle;
			dsvHandle = &dsv;
			width = (std::max)(1u, slot.desc.width >> info.depthStencil.mipLevel);
			height = (std::max)(1u, slot.desc.height >> info.depthStencil.mipLevel);

			if (clearDepth || clearStencil)
			{
				D3D12_CLEAR_FLAGS clearFlags{};
				if (clearDepth)
				{
					clearFlags |= D3D12_CLEAR_FLAG_DEPTH;
				}
				if (clearStencil)
				{
					clearFlags |= D3D12_CLEAR_FLAG_STENCIL;
				}
				_commandList->ClearDepthStencilView(
					dsv,
					clearFlags,
					info.depthStencil.clearDepth,
					info.depthStencil.clearStencil,
					0, nullptr);
			}
		}

		_commandList->OMSetRenderTargets(numColors, rtvHandles, FALSE, dsvHandle);

		// アタッチメント全域のビューポート/シザーをデフォルト設定する。
		if (width > 0 && height > 0)
		{
			SetViewport(Viewport{ 0.0f, 0.0f, static_cast<float>(width), static_cast<float>(height) });
			SetScissorRect(ScissorRect{ 0, 0, static_cast<int32_t>(width), static_cast<int32_t>(height) });
		}
	}

	void CommandContextD3D12::EndRendering()
	{
		// 現状やることはない。Resolve対応時にここで処理する。
	}

	void CommandContextD3D12::DrawIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount, BufferHandle countBuffer, uint64_t countOffset)
	{
		_commandList->ExecuteIndirect(
			_device.GetDrawIndirectSignature(),
			maxCount,
			_device.GetBufferSlot(argsBuffer).resource.Get(),
			argsOffset,
			countBuffer.IsValid() ? _device.GetBufferSlot(countBuffer).resource.Get() : nullptr,
			countOffset);
	}

	void CommandContextD3D12::DrawIndexedIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount, BufferHandle countBuffer, uint64_t countOffset)
	{
		_commandList->ExecuteIndirect(
			_device.GetDrawIndexedIndirectSignature(),
			maxCount,
			_device.GetBufferSlot(argsBuffer).resource.Get(),
			argsOffset,
			countBuffer.IsValid() ? _device.GetBufferSlot(countBuffer).resource.Get() : nullptr,
			countOffset);
	}

	void CommandContextD3D12::DispatchIndirect(BufferHandle argsBuffer, uint64_t argsOffset)
	{
		_commandList->ExecuteIndirect(
			_device.GetDispatchIndirectSignature(),
			1,
			_device.GetBufferSlot(argsBuffer).resource.Get(),
			argsOffset,
			nullptr,
			0);
	}

	void CommandContextD3D12::DispatchMeshIndirect(BufferHandle argsBuffer, uint64_t argsOffset, uint32_t maxCount)
	{
		_commandList->ExecuteIndirect(
			_device.GetDispatchMeshIndirectSignature(),
			maxCount,
			_device.GetBufferSlot(argsBuffer).resource.Get(),
			argsOffset,
			nullptr,
			0);
	}

	//----------------------------------------------------------------------
	// レイトレース加速構造のビルド
	//----------------------------------------------------------------------

	namespace
	{
		/** ビルド/更新に渡すジオメトリ記述(vertexSources があれば頂点バッファのアドレスだけ差し替える)。 */
		[[nodiscard]] std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> ResolveBlasGeometries(DeviceD3D12& device,
			const AccelStructSlotD3D12& slot, const zen::Span<const BlasVertexSource> vertexSources)
		{
			std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{ slot.geometries };
			if (!vertexSources.empty())
			{
				ZEN_EXPECTS_MSG(vertexSources.size() == geometries.size(), u8"vertexSources はジオメトリ数と同じ件数で渡す");
				for (size_t i{ 0 }; i < geometries.size(); ++i)
				{
					geometries[i].Triangles.VertexBuffer.StartAddress =
						device.GetGpuAddress(vertexSources[i].vertexBuffer, vertexSources[i].vertexOffsetBytes);
				}
			}
			return geometries;
		}
	}

	void CommandContextD3D12::BuildBlas(AccelStructHandle handle, const zen::Span<const BlasVertexSource> vertexSources)
	{
		const AccelStructSlotD3D12& slot{ _device.GetAccelStructSlot(handle) };
		ZEN_EXPECTS(!slot.isTlas && !slot.geometries.empty());
		ZEN_EXPECTS_MSG(slot.scratchVa != 0, u8"scratch を解放済みの BLAS は再ビルドできない(ReleaseAccelStructScratch)");

		const std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{ ResolveBlasGeometries(_device, slot, vertexSources) };
		const bool queryCompactedSize{ slot.compactionQuery != 0xFFFFFFFFu };
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
		build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		build.Inputs.Flags = d3d12::BlasBuildFlags(slot.allowUpdate, queryCompactedSize);
		build.Inputs.NumDescs = static_cast<UINT>(geometries.size());
		build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		build.Inputs.pGeometryDescs = geometries.data();
		build.DestAccelerationStructureData = slot.resultVa;
		build.ScratchAccelerationStructureData = slot.scratchVa;
		if (!queryCompactedSize)
		{
			_commandList->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
			return;
		}

		// 圧縮後サイズ: ビルドがクエリ領域(UAV)へ書き、同じ記録で readback へコピーする(Device::GetBlasCompactedSize が読む)。
		// クエリ領域は全 BLAS で共有するので、前のコピー(読み)→ 今回のビルド(書き)も同期する。
		const D3D12_GLOBAL_BARRIER beforeBuild
		{
			.SyncBefore = D3D12_BARRIER_SYNC_COPY,
			.SyncAfter = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE,
			.AccessBefore = D3D12_BARRIER_ACCESS_COPY_SOURCE,
			.AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS
		};
		const D3D12_BARRIER_GROUP beforeGroup{ .Type = D3D12_BARRIER_TYPE_GLOBAL, .NumBarriers = 1, .pGlobalBarriers = &beforeBuild };
		_commandList->Barrier(1, &beforeGroup);

		const D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_DESC postbuild
		{
			.DestBuffer = _device.GetCompactionQueryAddress(slot.compactionQuery),
			.InfoType = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_POSTBUILD_INFO_COMPACTED_SIZE
		};
		_commandList->BuildRaytracingAccelerationStructure(&build, 1, &postbuild);

		const D3D12_GLOBAL_BARRIER afterBuild
		{
			.SyncBefore = D3D12_BARRIER_SYNC_BUILD_RAYTRACING_ACCELERATION_STRUCTURE,
			.SyncAfter = D3D12_BARRIER_SYNC_COPY,
			.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
			.AccessAfter = D3D12_BARRIER_ACCESS_COPY_SOURCE
		};
		const D3D12_BARRIER_GROUP afterGroup{ .Type = D3D12_BARRIER_TYPE_GLOBAL, .NumBarriers = 1, .pGlobalBarriers = &afterBuild };
		_commandList->Barrier(1, &afterGroup);
		const uint64_t offset{ static_cast<uint64_t>(slot.compactionQuery) * sizeof(uint64_t) };
		_commandList->CopyBufferRegion(_device.GetCompactionReadbackBuffer(), offset, _device.GetCompactionQueryBuffer(), offset, sizeof(uint64_t));
	}

	void CommandContextD3D12::CopyBlasCompacted(AccelStructHandle dst, AccelStructHandle source)
	{
		const AccelStructSlotD3D12& dstSlot{ _device.GetAccelStructSlot(dst) };
		const AccelStructSlotD3D12& sourceSlot{ _device.GetAccelStructSlot(source) };
		ZEN_EXPECTS(!dstSlot.isTlas && !sourceSlot.isTlas);
		ZEN_EXPECTS_MSG(sourceSlot.compactionQuery != 0xFFFFFFFFu, u8"CopyBlasCompacted の source は allowCompaction の BLAS");
		_commandList->CopyRaytracingAccelerationStructure(dstSlot.resultVa, sourceSlot.resultVa,
			D3D12_RAYTRACING_ACCELERATION_STRUCTURE_COPY_MODE_COMPACT);
	}

	void CommandContextD3D12::UpdateBlas(AccelStructHandle handle, const zen::Span<const BlasVertexSource> vertexSources)
	{
		const AccelStructSlotD3D12& slot{ _device.GetAccelStructSlot(handle) };
		ZEN_EXPECTS(!slot.isTlas && !slot.geometries.empty());
		ZEN_EXPECTS_MSG(slot.allowUpdate, u8"UpdateBlas は BlasDesc::allowUpdate で作った BLAS のみ");
		ZEN_EXPECTS_MSG(slot.scratchVa != 0, u8"scratch を解放済みの BLAS は更新できない(ReleaseAccelStructScratch)");

		const std::vector<D3D12_RAYTRACING_GEOMETRY_DESC> geometries{ ResolveBlasGeometries(_device, slot, vertexSources) };
		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
		build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		build.Inputs.Flags = d3d12::BlasBuildFlags(true) | D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PERFORM_UPDATE;
		build.Inputs.NumDescs = static_cast<UINT>(geometries.size());
		build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		build.Inputs.pGeometryDescs = geometries.data();
		build.SourceAccelerationStructureData = slot.resultVa; // その場で更新(source = dest)
		build.DestAccelerationStructureData = slot.resultVa;
		build.ScratchAccelerationStructureData = slot.scratchVa;
		_commandList->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
	}

	void CommandContextD3D12::BuildTlas(AccelStructHandle handle, zen::Span<const TlasInstance> instances)
	{
		const AccelStructSlotD3D12& slot{ _device.GetAccelStructSlot(handle) };
		ZEN_EXPECTS(slot.isTlas && instances.size() <= slot.maxInstances);

		// インスタンス記述子をこのフレームのトランジェントへ書く(要 16B アライン)。
		const size_t instanceCount{ instances.size() > 0 ? instances.size() : 1 };
		const uint64_t sizeInBytes{ sizeof(D3D12_RAYTRACING_INSTANCE_DESC) * instanceCount };
		const TransientAllocation allocation{ _device.AllocateTransient(
			sizeInBytes, D3D12_RAYTRACING_INSTANCE_DESCS_BYTE_ALIGNMENT) };
		auto* descs{ reinterpret_cast<D3D12_RAYTRACING_INSTANCE_DESC*>(allocation.cpuAddress) };
		for (size_t i{ 0 }; i < instances.size(); ++i)
		{
			const TlasInstance& instance{ instances[i] };
			D3D12_RAYTRACING_INSTANCE_DESC d{};
			static_assert(sizeof(d.Transform) == sizeof(instance.transform));
			std::memcpy(d.Transform, instance.transform, sizeof(d.Transform));
			d.InstanceID = instance.instanceId & 0xFFFFFFu;
			d.InstanceMask = instance.mask;
			d.InstanceContributionToHitGroupIndex = 0; // インライン RayQuery のみ=シェーダテーブル不使用
			ZEN_EXPECTS_MSG(!((instance.flags & TlasInstanceFlags::ForceOpaque) != TlasInstanceFlags::None
				&& (instance.flags & TlasInstanceFlags::ForceNonOpaque) != TlasInstanceFlags::None),
				u8"ForceOpaque と ForceNonOpaque は同時に指定できない");
			d.Flags = d3d12::ToInstanceFlags(instance.flags);
			d.AccelerationStructure = _device.GetAccelStructSlot(instance.blas).resultVa;
			descs[i] = d;
		}

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
		build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_TOP_LEVEL;
		build.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		build.Inputs.NumDescs = static_cast<UINT>(instances.size());
		build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		build.Inputs.InstanceDescs = allocation.gpuAddress;
		build.DestAccelerationStructureData = slot.resultVa;
		build.ScratchAccelerationStructureData = slot.scratchVa;
		_commandList->BuildRaytracingAccelerationStructure(&build, 0, nullptr);
	}

	void CommandContextD3D12::Barrier(zen::Span<const GlobalBarrier> barriers)
	{
		if (barriers.empty())
		{
			return;
		}

		std::vector<D3D12_GLOBAL_BARRIER> globalBarriers;
		globalBarriers.reserve(barriers.size());
		for (const GlobalBarrier& barrier : barriers)
		{
			const d3d12::SyncAccess before{ d3d12::ToSyncAccess(barrier.before) };
			const d3d12::SyncAccess after{ d3d12::ToSyncAccess(barrier.after) };
			globalBarriers.push_back(D3D12_GLOBAL_BARRIER
				{
					.SyncBefore = before.sync,
					.SyncAfter = after.sync,
					.AccessBefore = before.access,
					.AccessAfter = after.access
				});
		}

		const D3D12_BARRIER_GROUP group
		{
			.Type = D3D12_BARRIER_TYPE_GLOBAL,
			.NumBarriers = NarrowCast<uint32_t>(globalBarriers.size()),
			.pGlobalBarriers = globalBarriers.data()
		};
		_commandList->Barrier(1, &group);
	}

	namespace
	{
		enum class SplitBarrierPhase : uint8_t
		{
			None = 0,
			Begin,
			End
		};
	}

	static D3D12_TEXTURE_BARRIER ToD3D12TextureBarrier(DeviceD3D12& device, const TextureBarrier& barrier, SplitBarrierPhase splitPhase)
	{
		const d3d12::SyncAccess before{ d3d12::ToTextureSyncAccess(barrier.before) };
		const d3d12::SyncAccess after{ d3d12::ToTextureSyncAccess(barrier.after) };

		// discard = エイリアシングの有効化。直前の使用者(beforeのsync)とは同期するが、
		// レイアウトと内容は引き継がない(LayoutBefore=UNDEFINED)。
		const bool undefinedBefore{ barrier.discard || barrier.before == PipelineAccess::Undefined };

		// サブリソース範囲。既定(IsAllSubresources)は全サブリソース(IndexOrFirstMipLevel=0xFFFFFFFF)。
		// 範囲指定時は「count 0 = base から残り全部」を desc で解決して具体値にする(mip チェーン内の
		// SRV read / UAV write 分離など、mip/slice 単位のレイアウト遷移に使う)。
		// 3D テクスチャのサブリソースは mip のみ(depth は slice ではない)なので NumArraySlices=1 固定。
		const TextureSlotD3D12& slot{ device.GetTextureSlot(barrier.texture) };
		D3D12_BARRIER_SUBRESOURCE_RANGE subresources
		{
			.IndexOrFirstMipLevel = 0xFFFFFFFFu,
			.NumMipLevels = 0,
			.FirstArraySlice = 0,
			.NumArraySlices = 0,
			.FirstPlane = 0,
			.NumPlanes = 0
		};
		const TextureSubresourceRange& range{ barrier.subresources };
		const bool wholeResource{ range.IsAllSubresources() };
		if (!wholeResource)
		{
			const TextureDesc& desc{ slot.desc };
			const bool is3D{ desc.dimension == TextureDimension::Texture3D };
			const uint32_t mipCount{ range.mipCount != 0
				? range.mipCount : static_cast<uint32_t>(desc.numMipLevels) - range.baseMip };
			const uint32_t sliceCount{ is3D ? 1u : (range.sliceCount != 0
				? range.sliceCount : static_cast<uint32_t>(desc.depthOrArraySize) - range.firstSlice) };
			subresources.IndexOrFirstMipLevel = range.baseMip;
			subresources.NumMipLevels = mipCount;
			subresources.FirstArraySlice = is3D ? 0u : range.firstSlice;
			subresources.NumArraySlices = sliceCount;
			subresources.FirstPlane = 0;
			subresources.NumPlanes = 1;
		}

		// DISCARD フラグは**全サブリソース対象のときのみ**有効(D3D12 の要件)。部分範囲の初回使用は
		// LayoutBefore=UNDEFINED(+NO_ACCESS)のみで表現する(内容未定義の遷移として合法)。
		const bool discardFlag{ undefinedBefore && wholeResource };

		return D3D12_TEXTURE_BARRIER
		{
			.SyncBefore = (splitPhase == SplitBarrierPhase::End) ? D3D12_BARRIER_SYNC_SPLIT
				: (barrier.externallySynchronized ? D3D12_BARRIER_SYNC_NONE : before.sync),
			.SyncAfter = (splitPhase == SplitBarrierPhase::Begin) ? D3D12_BARRIER_SYNC_SPLIT
				: (barrier.externallySynchronized ? D3D12_BARRIER_SYNC_NONE : after.sync),
			.AccessBefore = (undefinedBefore || barrier.externallySynchronized) ? D3D12_BARRIER_ACCESS_NO_ACCESS : before.access,
			.AccessAfter = barrier.externallySynchronized ? D3D12_BARRIER_ACCESS_NO_ACCESS : after.access,
			.LayoutBefore = undefinedBefore ? D3D12_BARRIER_LAYOUT_UNDEFINED : d3d12::ToTextureLayout(barrier.before),
			.LayoutAfter = d3d12::ToTextureLayout(barrier.after),
			.pResource = slot.resource.Get(),
			.Subresources = subresources,
			.Flags = discardFlag ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD : D3D12_TEXTURE_BARRIER_FLAG_NONE
		};
	}

	static void SubmitTextureBarriers(DeviceD3D12& device, ID3D12GraphicsCommandListX* commandList, zen::Span<const TextureBarrier> barriers, SplitBarrierPhase splitPhase)
	{
		if (barriers.empty())
		{
			return;
		}

		std::vector<D3D12_TEXTURE_BARRIER> textureBarriers;
		textureBarriers.reserve(barriers.size());
		for (const TextureBarrier& barrier : barriers)
		{
			textureBarriers.push_back(ToD3D12TextureBarrier(device, barrier, splitPhase));
		}

		const D3D12_BARRIER_GROUP group
		{
			.Type = D3D12_BARRIER_TYPE_TEXTURE,
			.NumBarriers = NarrowCast<uint32_t>(textureBarriers.size()),
			.pTextureBarriers = textureBarriers.data()
		};
		commandList->Barrier(1, &group);
	}

	void CommandContextD3D12::ClearSamplerFeedback(SamplerFeedbackHandle feedback)
	{
		SamplerFeedbackSlotD3D12& slot{ _device.GetSamplerFeedbackSlot(feedback) };
		// MinMip のフィードバックマップは 0xFF で「未サンプル」。前の使用(シェーダの書き込み・デコード)の後に並べる。
		const D3D12_TEXTURE_BARRIER before{
			.SyncBefore = D3D12_BARRIER_SYNC_ALL, .SyncAfter = D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW,
			.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, // デコード後も UNORDERED_ACCESS へ戻している
			.AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
			.LayoutBefore = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS, .LayoutAfter = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS,
			.pResource = slot.resource.Get(), .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
			.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE };
		const D3D12_BARRIER_GROUP beforeGroup{ .Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1, .pTextureBarriers = &before };
		_commandList->Barrier(1, &beforeGroup);
		const UINT clearValue[4]{ 0xFFu, 0xFFu, 0xFFu, 0xFFu };
		_commandList->ClearUnorderedAccessViewUint(_device.GetBindlessResourceHeap().GetGpuHandle(slot.uavIndex),
			slot.clearHeap->GetCPUDescriptorHandleForHeapStart(), slot.resource.Get(), clearValue, 0, nullptr);
		const D3D12_TEXTURE_BARRIER after{
			.SyncBefore = D3D12_BARRIER_SYNC_CLEAR_UNORDERED_ACCESS_VIEW, .SyncAfter = D3D12_BARRIER_SYNC_ALL_SHADING,
			.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, .AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
			.LayoutBefore = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS, .LayoutAfter = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS,
			.pResource = slot.resource.Get(), .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
			.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE };
		const D3D12_BARRIER_GROUP afterGroup{ .Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 1, .pTextureBarriers = &after };
		_commandList->Barrier(1, &afterGroup);
	}

	void CommandContextD3D12::ResolveSamplerFeedback(SamplerFeedbackHandle feedback, TextureHandle dst, PipelineAccess dstBefore,
		PipelineAccess dstAfter)
	{
		SamplerFeedbackSlotD3D12& slot{ _device.GetSamplerFeedbackSlot(feedback) };
		ID3D12Resource* const dstResource{ _device.GetD3D12Resource(dst) };
		// デコード先は全体を上書きするが、直前の使い方(同じ実行内のコピー元など)の完了は待つ(初回 = Undefined だけ待たない)。
		const bool dstUndefined{ dstBefore == PipelineAccess::Undefined };
		const d3d12::SyncAccess dstBeforeAccess{ dstUndefined ? d3d12::SyncAccess{ D3D12_BARRIER_SYNC_NONE, D3D12_BARRIER_ACCESS_NO_ACCESS }
			: d3d12::ToTextureSyncAccess(dstBefore) };
		const D3D12_TEXTURE_BARRIER toResolve[2]{
			{ .SyncBefore = D3D12_BARRIER_SYNC_ALL_SHADING, .SyncAfter = D3D12_BARRIER_SYNC_RESOLVE,
				.AccessBefore = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS, .AccessAfter = D3D12_BARRIER_ACCESS_RESOLVE_SOURCE,
				.LayoutBefore = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS, .LayoutAfter = D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE,
				.pResource = slot.resource.Get(), .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
				.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE },
			{ .SyncBefore = dstBeforeAccess.sync, .SyncAfter = D3D12_BARRIER_SYNC_RESOLVE,
				.AccessBefore = dstUndefined ? D3D12_BARRIER_ACCESS_NO_ACCESS : dstBeforeAccess.access, .AccessAfter = D3D12_BARRIER_ACCESS_RESOLVE_DEST,
				.LayoutBefore = dstUndefined ? D3D12_BARRIER_LAYOUT_UNDEFINED : d3d12::ToTextureLayout(dstBefore),
				.LayoutAfter = D3D12_BARRIER_LAYOUT_RESOLVE_DEST,
				.pResource = dstResource, .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
				.Flags = dstUndefined ? D3D12_TEXTURE_BARRIER_FLAG_DISCARD : D3D12_TEXTURE_BARRIER_FLAG_NONE },
		};
		const D3D12_BARRIER_GROUP toGroup{ .Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 2, .pTextureBarriers = toResolve };
		_commandList->Barrier(1, &toGroup);
		// MinMip のデコード: 全 mip のマップ → 対の mip 0 を領域で割った寸法の R8_UINT 1 枚(値 = 最も細かい mip)。
		_commandList->ResolveSubresourceRegion(dstResource, 0, 0, 0, slot.resource.Get(), 0xFFFFFFFFu, nullptr,
			DXGI_FORMAT_R8_UINT, D3D12_RESOLVE_MODE_DECODE_SAMPLER_FEEDBACK);
		const d3d12::SyncAccess dstAfterAccess{ d3d12::ToTextureSyncAccess(dstAfter) };
		const D3D12_TEXTURE_BARRIER fromResolve[2]{
			{ .SyncBefore = D3D12_BARRIER_SYNC_RESOLVE, .SyncAfter = D3D12_BARRIER_SYNC_ALL_SHADING,
				.AccessBefore = D3D12_BARRIER_ACCESS_RESOLVE_SOURCE, .AccessAfter = D3D12_BARRIER_ACCESS_UNORDERED_ACCESS,
				.LayoutBefore = D3D12_BARRIER_LAYOUT_RESOLVE_SOURCE, .LayoutAfter = D3D12_BARRIER_LAYOUT_UNORDERED_ACCESS,
				.pResource = slot.resource.Get(), .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
				.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE },
			{ .SyncBefore = D3D12_BARRIER_SYNC_RESOLVE, .SyncAfter = dstAfterAccess.sync,
				.AccessBefore = D3D12_BARRIER_ACCESS_RESOLVE_DEST, .AccessAfter = dstAfterAccess.access,
				.LayoutBefore = D3D12_BARRIER_LAYOUT_RESOLVE_DEST, .LayoutAfter = d3d12::ToTextureLayout(dstAfter),
				.pResource = dstResource, .Subresources = { .IndexOrFirstMipLevel = 0xFFFFFFFFu },
				.Flags = D3D12_TEXTURE_BARRIER_FLAG_NONE },
		};
		const D3D12_BARRIER_GROUP fromGroup{ .Type = D3D12_BARRIER_TYPE_TEXTURE, .NumBarriers = 2, .pTextureBarriers = fromResolve };
		_commandList->Barrier(1, &fromGroup);
	}

	void CommandContextD3D12::TextureLayoutBarrier(zen::Span<const TextureBarrier> barriers)
	{
		SubmitTextureBarriers(_device, _commandList.Get(), barriers, SplitBarrierPhase::None);
	}

	void CommandContextD3D12::TextureLayoutBarrierBegin(zen::Span<const TextureBarrier> barriers)
	{
		SubmitTextureBarriers(_device, _commandList.Get(), barriers, SplitBarrierPhase::Begin);
	}

	void CommandContextD3D12::TextureLayoutBarrierEnd(zen::Span<const TextureBarrier> barriers)
	{
		SubmitTextureBarriers(_device, _commandList.Get(), barriers, SplitBarrierPhase::End);
	}

	void CommandContextD3D12::CopyBuffer(BufferHandle dst, uint64_t dstOffset, BufferHandle src, uint64_t srcOffset, uint64_t sizeInBytes)
	{
		_commandList->CopyBufferRegion(
			_device.GetBufferSlot(dst).resource.Get(), dstOffset,
			_device.GetBufferSlot(src).resource.Get(), srcOffset,
			sizeInBytes);
	}

	namespace
	{
		/** サブリソース(mip × 1 スライス)全域を表す領域。全域版コピーは region 版へ委譲する(コピー経路は 1 本)。 */
		[[nodiscard]] TextureCopyRegion WholeSubresource(uint32_t mipLevel, uint32_t arraySlice)
		{
			TextureCopyRegion region{};
			region.mipLevel = static_cast<uint8_t>(mipLevel);
			region.firstSlice = static_cast<uint16_t>(arraySlice);
			region.sliceCount = 1;
			return region;
		}
	}

	void CommandContextD3D12::CopyBufferToTexture(TextureHandle dst, uint32_t mipLevel, uint32_t arraySlice, BufferHandle src, uint64_t srcOffset)
	{
		CopyBufferToTexture(dst, WholeSubresource(mipLevel, arraySlice), src, srcOffset);
	}

	void CommandContextD3D12::CopyTextureToBuffer(BufferHandle dst, uint64_t dstOffset, TextureHandle src, uint32_t mipLevel, uint32_t arraySlice)
	{
		CopyTextureToBuffer(dst, dstOffset, src, WholeSubresource(mipLevel, arraySlice));
	}

	void CommandContextD3D12::CopyTexture(TextureHandle dst, TextureHandle src)
	{
		_commandList->CopyResource(
			_device.GetTextureSlot(dst).resource.Get(),
			_device.GetTextureSlot(src).resource.Get());
	}

	//----------------------------------------------------------------------
	// 部分領域コピー
	//----------------------------------------------------------------------

	namespace
	{
		/** 領域がブロック境界・mip 範囲に収まっているかの検証(デバッグ)。 */
		void ValidateCopyRegion(const TextureDesc& desc, const ResolvedTextureCopyRegion& region)
		{
			const TextureFormatInfo info{ GetTextureFormatInfo(desc.format) };
			const TextureMipExtent mip{ GetTextureMipExtent(desc, region.mipLevel) };
			ZEN_EXPECTS(region.mipLevel < desc.numMipLevels);
			ZEN_EXPECTS(region.x % info.blockWidth == 0 && region.y % info.blockHeight == 0);
			ZEN_EXPECTS(region.width > 0 && region.height > 0 && region.depth > 0);
			ZEN_EXPECTS(region.x + region.width <= mip.width);
			ZEN_EXPECTS(region.y + region.height <= mip.height);
			ZEN_EXPECTS(region.z + region.depth <= mip.depth);
			ZEN_EXPECTS(region.firstSlice + region.sliceCount <= mip.arraySize);
			(void)info; (void)mip;
		}

		/** 1 スライス分のバッファ側 footprint(領域寸法・256 整列ピッチ)。 */
		[[nodiscard]] D3D12_PLACED_SUBRESOURCE_FOOTPRINT MakeRegionFootprint(
			ID3D12Resource* texture, const ResolvedTextureCopyRegion& region, const TextureUploadLayout& layout, uint64_t bufferOffset)
		{
			return D3D12_PLACED_SUBRESOURCE_FOOTPRINT
			{
				.Offset = bufferOffset,
				.Footprint =
				{
					// フットプリントのフォーマットはリソースの(深度なら Typeless の)ものを使う。
					.Format = texture->GetDesc().Format,
					.Width = region.width,
					.Height = region.height,
					.Depth = region.depth,
					.RowPitch = layout.rowPitchInBytes
				}
			};
		}
	}

	void CommandContextD3D12::CopyBufferToTexture(TextureHandle dst, const TextureCopyRegion& dstRegion, BufferHandle src, uint64_t srcOffset)
	{
		const TextureSlotD3D12& dstSlot{ _device.GetTextureSlot(dst) };
		const ResolvedTextureCopyRegion region{ ResolveTextureCopyRegion(dstSlot.desc, dstRegion) };
		ValidateCopyRegion(dstSlot.desc, region);
		ZEN_EXPECTS(srcOffset % TexturePlacementAlignment == 0);

		const TextureUploadLayout layout{ ComputeTextureUploadLayout(dstSlot.desc.format, region.width, region.height, region.depth, region.sliceCount) };
		ID3D12Resource* dstResource{ dstSlot.resource.Get() };
		ID3D12Resource* srcResource{ _device.GetBufferSlot(src).resource.Get() };

		for (uint32_t i{ 0 }; i < region.sliceCount; ++i)
		{
			const D3D12_TEXTURE_COPY_LOCATION dstLocation
			{
				.pResource = dstResource,
				.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
				.SubresourceIndex = region.mipLevel + (region.firstSlice + i) * dstSlot.desc.numMipLevels
			};
			const D3D12_TEXTURE_COPY_LOCATION srcLocation
			{
				.pResource = srcResource,
				.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
				.PlacedFootprint = MakeRegionFootprint(dstResource, region, layout, srcOffset + i * layout.slicePitchInBytes)
			};
			_commandList->CopyTextureRegion(&dstLocation, region.x, region.y, region.z, &srcLocation, nullptr);
		}
	}

	void CommandContextD3D12::CopyTextureToBuffer(BufferHandle dst, uint64_t dstOffset, TextureHandle src, const TextureCopyRegion& srcRegion)
	{
		const TextureSlotD3D12& srcSlot{ _device.GetTextureSlot(src) };
		const ResolvedTextureCopyRegion region{ ResolveTextureCopyRegion(srcSlot.desc, srcRegion) };
		ValidateCopyRegion(srcSlot.desc, region);
		ZEN_EXPECTS(dstOffset % TexturePlacementAlignment == 0);

		const TextureUploadLayout layout{ ComputeTextureUploadLayout(srcSlot.desc.format, region.width, region.height, region.depth, region.sliceCount) };
		ID3D12Resource* srcResource{ srcSlot.resource.Get() };
		ID3D12Resource* dstResource{ _device.GetBufferSlot(dst).resource.Get() };

		const D3D12_BOX box
		{
			.left = region.x, .top = region.y, .front = region.z,
			.right = region.x + region.width, .bottom = region.y + region.height, .back = region.z + region.depth
		};
		for (uint32_t i{ 0 }; i < region.sliceCount; ++i)
		{
			const D3D12_TEXTURE_COPY_LOCATION dstLocation
			{
				.pResource = dstResource,
				.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
				.PlacedFootprint = MakeRegionFootprint(srcResource, region, layout, dstOffset + i * layout.slicePitchInBytes)
			};
			const D3D12_TEXTURE_COPY_LOCATION srcLocation
			{
				.pResource = srcResource,
				.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
				.SubresourceIndex = region.mipLevel + (region.firstSlice + i) * srcSlot.desc.numMipLevels
			};
			_commandList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, &box);
		}
	}

	void CommandContextD3D12::CopyTextureRegion(TextureHandle dst, const TextureCopyRegion& dstRegion, TextureHandle src, const TextureCopyRegion& srcRegion)
	{
		const TextureSlotD3D12& dstSlot{ _device.GetTextureSlot(dst) };
		const TextureSlotD3D12& srcSlot{ _device.GetTextureSlot(src) };
		ZEN_EXPECTS(dstSlot.desc.format == srcSlot.desc.format);

		const ResolvedTextureCopyRegion source{ ResolveTextureCopyRegion(srcSlot.desc, srcRegion) };
		ValidateCopyRegion(srcSlot.desc, source);

		// 転送先は配置(mip / firstSlice / xyz)だけを使い、寸法と slice 数は転送元に揃える。
		TextureCopyRegion dstPlacement{ dstRegion };
		dstPlacement.width = source.width;
		dstPlacement.height = source.height;
		dstPlacement.depth = source.depth;
		dstPlacement.sliceCount = static_cast<uint16_t>(source.sliceCount);
		const ResolvedTextureCopyRegion destination{ ResolveTextureCopyRegion(dstSlot.desc, dstPlacement) };
		ValidateCopyRegion(dstSlot.desc, destination);

		const D3D12_BOX box
		{
			.left = source.x, .top = source.y, .front = source.z,
			.right = source.x + source.width, .bottom = source.y + source.height, .back = source.z + source.depth
		};
		for (uint32_t i{ 0 }; i < source.sliceCount; ++i)
		{
			const D3D12_TEXTURE_COPY_LOCATION dstLocation
			{
				.pResource = dstSlot.resource.Get(),
				.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
				.SubresourceIndex = destination.mipLevel + (destination.firstSlice + i) * dstSlot.desc.numMipLevels
			};
			const D3D12_TEXTURE_COPY_LOCATION srcLocation
			{
				.pResource = srcSlot.resource.Get(),
				.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
				.SubresourceIndex = source.mipLevel + (source.firstSlice + i) * srcSlot.desc.numMipLevels
			};
			_commandList->CopyTextureRegion(&dstLocation, destination.x, destination.y, destination.z, &srcLocation, &box);
		}
	}

	void CommandContextD3D12::BeginEvent(const char8_t* name)
	{
		// UTF-8バイト列をそのまま const char* として渡す(PIX/D3DのANSIイベントはUTF-8で表示される)。
		const char* nameChars{ AsChar(name) };
#if defined(USE_PIX)
		PIXBeginEvent(_commandList.Get(), PIX_COLOR_INDEX(0), "%s", nameChars);
#else
		// PIX_EVENT_ANSI_VERSION(1)のANSI文字列イベント。PIX/RenderDocで表示される。
		_commandList->BeginEvent(1, nameChars, static_cast<UINT>(std::strlen(nameChars) + 1));
#endif
	}

	void CommandContextD3D12::EndEvent()
	{
#if defined(USE_PIX)
		PIXEndEvent(_commandList.Get());
#else
		_commandList->EndEvent();
#endif
	}

	void CommandContextD3D12::WriteTimestamp(uint32_t timestampIndex)
	{
		ZEN_EXPECTS(_queueType != CommandQueueType::Copy);
		if (timestampIndex >= MaxTimestampsPerFrame)
		{
			return; // フレーム内予算満杯(InvalidTimestampIndex)= 計測スキップ。ヒープ外へ書かない
		}
		_commandList->EndQuery(_device.GetTimestampQueryHeap(), D3D12_QUERY_TYPE_TIMESTAMP, _device.GetTimestampGlobalIndex(timestampIndex));
	}
}
