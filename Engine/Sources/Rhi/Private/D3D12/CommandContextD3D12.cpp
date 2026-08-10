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
			if (info.depthStencil.readOnly)
			{
				// 読み取り専用 DSV(D3D12_DSV_FLAG_READ_ONLY_DEPTH)。リソース状態 DEPTH_READ と整合する。
				// クリアは書き込みなので readOnly と両立しない(呼び出し側の宣言ミス)。
				ZEN_EXPECTS(info.depthStencil.depthAction != DepthStencilTargetAction::Clear_Store
					&& info.depthStencil.depthAction != DepthStencilTargetAction::Clear_DontStore);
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

			switch (info.depthStencil.depthAction)
			{
			case DepthStencilTargetAction::Clear_Store:
			case DepthStencilTargetAction::Clear_DontStore:
				_commandList->ClearDepthStencilView(
					dsv,
					D3D12_CLEAR_FLAG_DEPTH,
					info.depthStencil.clearDepth,
					info.depthStencil.clearStencil,
					0, nullptr);
				break;
			default:
				break;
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

	void CommandContextD3D12::BuildBlas(AccelStructHandle handle)
	{
		const AccelStructSlotD3D12& slot{ _device.GetAccelStructSlot(handle) };
		ZEN_EXPECTS(!slot.isTlas && !slot.geometries.empty());

		D3D12_BUILD_RAYTRACING_ACCELERATION_STRUCTURE_DESC build{};
		build.Inputs.Type = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_TYPE_BOTTOM_LEVEL;
		build.Inputs.Flags = D3D12_RAYTRACING_ACCELERATION_STRUCTURE_BUILD_FLAG_PREFER_FAST_TRACE;
		build.Inputs.NumDescs = static_cast<UINT>(slot.geometries.size());
		build.Inputs.DescsLayout = D3D12_ELEMENTS_LAYOUT_ARRAY;
		build.Inputs.pGeometryDescs = slot.geometries.data();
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
			d.Flags = D3D12_RAYTRACING_INSTANCE_FLAG_NONE;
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
			.SyncBefore = (splitPhase == SplitBarrierPhase::End) ? D3D12_BARRIER_SYNC_SPLIT : before.sync,
			.SyncAfter = (splitPhase == SplitBarrierPhase::Begin) ? D3D12_BARRIER_SYNC_SPLIT : after.sync,
			.AccessBefore = undefinedBefore ? D3D12_BARRIER_ACCESS_NO_ACCESS : before.access,
			.AccessAfter = after.access,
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

	void CommandContextD3D12::CopyBufferToTexture(TextureHandle dst, uint32_t mipLevel, uint32_t arraySlice, BufferHandle src, uint64_t srcOffset)
	{
		const TextureSlotD3D12& dstSlot{ _device.GetTextureSlot(dst) };
		ID3D12Resource* dstResource{ dstSlot.resource.Get() };

		const uint32_t subresourceIndex{ mipLevel + arraySlice * dstSlot.desc.numMipLevels };

		const D3D12_RESOURCE_DESC resourceDesc{ dstResource->GetDesc() };
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		_device.GetD3D12Device()->GetCopyableFootprints(&resourceDesc, subresourceIndex, 1, srcOffset, &footprint, nullptr, nullptr, nullptr);

		const D3D12_TEXTURE_COPY_LOCATION dstLocation
		{
			.pResource = dstResource,
			.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
			.SubresourceIndex = subresourceIndex
		};
		const D3D12_TEXTURE_COPY_LOCATION srcLocation
		{
			.pResource = _device.GetBufferSlot(src).resource.Get(),
			.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
			.PlacedFootprint = footprint
		};

		_commandList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, nullptr);
	}

	void CommandContextD3D12::CopyTextureToBuffer(BufferHandle dst, uint64_t dstOffset, TextureHandle src, uint32_t mipLevel, uint32_t arraySlice)
	{
		const TextureSlotD3D12& srcSlot{ _device.GetTextureSlot(src) };
		ID3D12Resource* srcResource{ srcSlot.resource.Get() };

		const uint32_t subresourceIndex{ mipLevel + arraySlice * srcSlot.desc.numMipLevels };

		const D3D12_RESOURCE_DESC resourceDesc{ srcResource->GetDesc() };
		D3D12_PLACED_SUBRESOURCE_FOOTPRINT footprint{};
		_device.GetD3D12Device()->GetCopyableFootprints(&resourceDesc, subresourceIndex, 1, dstOffset, &footprint, nullptr, nullptr, nullptr);

		const D3D12_TEXTURE_COPY_LOCATION dstLocation
		{
			.pResource = _device.GetBufferSlot(dst).resource.Get(),
			.Type = D3D12_TEXTURE_COPY_TYPE_PLACED_FOOTPRINT,
			.PlacedFootprint = footprint
		};
		const D3D12_TEXTURE_COPY_LOCATION srcLocation
		{
			.pResource = srcResource,
			.Type = D3D12_TEXTURE_COPY_TYPE_SUBRESOURCE_INDEX,
			.SubresourceIndex = subresourceIndex
		};

		_commandList->CopyTextureRegion(&dstLocation, 0, 0, 0, &srcLocation, nullptr);
	}

	void CommandContextD3D12::CopyTexture(TextureHandle dst, TextureHandle src)
	{
		_commandList->CopyResource(
			_device.GetTextureSlot(dst).resource.Get(),
			_device.GetTextureSlot(src).resource.Get());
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
