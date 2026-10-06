#include <ZnRhi/Rhi.h>

#include <ZnRhi/Null/CommandContextNull.h>
#include <ZnRhi/Null/SwapChainNull.h>
#include <ZnCore/Memory/Memory.h>

namespace zen::rhi
{
	DeviceNull::DeviceNull() = default;

	DeviceNull::~DeviceNull()
	{
		// 残っている mapped バッファと transient メモリを解放する。
		for (uint32_t ring{ 0 }; ring < MaxFramesInFlight; ++ring)
		{
			FreeTransientRing(ring);
		}
	}

	ResultCode DeviceNull::Init(const DeviceDesc& desc)
	{
		_gpuProfilerBackend = desc.gpuProfilerBackend;
		for (uint8_t i{ 0 }; i < static_cast<uint8_t>(CommandQueueType::Count); ++i)
		{
			_queues[i] = std::make_unique<CommandQueueNull>(*this, static_cast<CommandQueueType>(i));
			_queues[i]->Init();
		}
		return ResultCode::Success;
	}

	void DeviceNull::BeginFrame()
	{
		++_frameCount;
		_frameRingIndex = (_frameRingIndex + 1) % MaxFramesInFlight;
		// MaxFramesInFlight 前のフレームの transient メモリはもう GPU(存在しないが)に使われていないので解放。
		FreeTransientRing(_frameRingIndex);
		DrainRetireCallbacks();
	}

	void DeviceNull::FreeTransientRing(uint32_t ringIndex)
	{
		for (void* pointer : _transientAllocations[ringIndex])
		{
			Memory::Deallocate(pointer);
		}
		_transientAllocations[ringIndex].clear();
	}

	TextureHandle DeviceNull::CreateTexture(const TextureCreateDesc& desc)
	{
		const TextureHandle handle{ _textures.Allocate() };
		TextureSlotNull& slot{ _textures.Get(handle) };
		slot.desc = desc;
		if ((desc.usage & TextureUsage::ShaderResource) != TextureUsage::None)
		{
			slot.srvIndex = 0;
		}
		if ((desc.usage & TextureUsage::UnorderedAccess) != TextureUsage::None)
		{
			slot.uavIndex = 0;
		}
		return handle;
	}

	TextureHandle DeviceNull::CreateTexture(const TextureCreateDesc& desc, HeapHandle /*heap*/, uint64_t /*offsetInBytes*/)
	{
		return CreateTexture(desc);
	}

	void DeviceNull::DestroyTexture(TextureHandle handle)
	{
		if (_textures.IsValid(handle))
		{
			_textures.Free(handle);
		}
	}

	TextureHandle DeviceNull::RegisterBackBuffer(const TextureDesc& desc)
	{
		const TextureHandle handle{ _textures.Allocate() };
		TextureSlotNull& slot{ _textures.Get(handle) };
		slot.desc = desc;
		slot.srvIndex = 0;
		return handle;
	}

	HeapHandle DeviceNull::CreateHeap(uint64_t sizeInBytes, ResidencyPriority /*priority*/, const char8_t* /*debugName*/)
	{
		const HeapHandle handle{ _heaps.Allocate() };
		_heaps.Get(handle).sizeInBytes = sizeInBytes;
		return handle;
	}

	void DeviceNull::DestroyHeap(HeapHandle handle)
	{
		if (_heaps.IsValid(handle))
		{
			_heaps.Free(handle);
		}
	}

	MemoryRequirements DeviceNull::GetTextureMemoryRequirements(const TextureDesc& desc) const
	{
		// だいたいの見積もり(4bpp 想定)。エイリアシング配置のロジックが破綻しない程度の値を返せばよい。
		const uint64_t bytes{ static_cast<uint64_t>(desc.width) * desc.height * desc.depthOrArraySize * 4 };
		return MemoryRequirements{ .sizeInBytes = bytes, .alignment = 65536 };
	}

	BufferHandle DeviceNull::CreateBuffer(const BufferDesc& desc)
	{
		const BufferHandle handle{ _buffers.Allocate() };
		BufferSlotNull& slot{ _buffers.Get(handle) };
		slot.desc = desc;
		if ((desc.usage & BufferUsage::ShaderResource) != BufferUsage::None)
		{
			slot.srvIndex = 0;
		}
		if ((desc.usage & BufferUsage::UnorderedAccess) != BufferUsage::None)
		{
			slot.uavIndex = 0;
		}

		// Upload/Readback バッファは呼び出し側が CPU から読み書きするため、実メモリを用意する。
		if (desc.memory != MemoryAccess::GpuOnly && desc.sizeInBytes > 0)
		{
			slot.mappedAddress = Memory::Allocate(desc.sizeInBytes, 256, Memory::Tag::Containers);
		}
		slot.gpuAddress = (_nextDummyGpuAddress += 65536);
		return handle;
	}

	void DeviceNull::DestroyBuffer(BufferHandle handle)
	{
		if (!_buffers.IsValid(handle))
		{
			return;
		}
		if (void* const mapped{ _buffers.Get(handle).mappedAddress })
		{
			Memory::Deallocate(mapped);
		}
		_buffers.Free(handle);
	}

	PipelineHandle DeviceNull::CreateGraphicsPipeline(const GraphicsPipelineDesc& /*desc*/)
	{
		const PipelineHandle handle{ _pipelines.Allocate() };
		_pipelines.Get(handle).isCompute = false;
		return handle;
	}

	PipelineHandle DeviceNull::CreateMeshPipeline(const MeshPipelineDesc& /*desc*/)
	{
		const PipelineHandle handle{ _pipelines.Allocate() };
		_pipelines.Get(handle).isCompute = false;
		return handle;
	}

	PipelineHandle DeviceNull::CreateComputePipeline(const ComputePipelineDesc& /*desc*/)
	{
		const PipelineHandle handle{ _pipelines.Allocate() };
		_pipelines.Get(handle).isCompute = true;
		return handle;
	}

	void DeviceNull::DestroyPipeline(PipelineHandle handle)
	{
		if (_pipelines.IsValid(handle))
		{
			_pipelines.Free(handle);
		}
	}

	TextureUploadLayout DeviceNull::GetTextureUploadLayout(TextureHandle handle, uint32_t mipLevel) const
	{
		// 1 サブリソース全域 = 領域 {mip, 全域} と同じ計算(フォーマット表から D3D12 と同じ 256/512 整列で出す)。
		TextureCopyRegion region{};
		region.mipLevel = static_cast<uint8_t>(mipLevel);
		region.sliceCount = 1;
		return GetTextureUploadLayout(handle, region);
	}

	TextureUploadLayout DeviceNull::GetTextureUploadLayout(TextureHandle handle, const TextureCopyRegion& region) const
	{
		const TextureDesc& desc{ _textures.Get(handle).desc };
		const ResolvedTextureCopyRegion resolved{ ResolveTextureCopyRegion(desc, region) };
		return ComputeTextureUploadLayout(desc.format, resolved.width, resolved.height, resolved.depth, resolved.sliceCount);
	}

	SamplerHandle DeviceNull::CreateSampler(const SamplerDesc& desc)
	{
		const SamplerHandle handle{ _samplers.Allocate() };
		SamplerSlotNull& slot{ _samplers.Get(handle) };
		slot.desc = desc;
		slot.desc.debugName = nullptr;
		slot.index = 0;
		return handle;
	}

	void DeviceNull::DestroySampler(SamplerHandle handle)
	{
		if (_samplers.IsValid(handle))
		{
			_samplers.Free(handle);
		}
	}

	TransientAllocation DeviceNull::AllocateTransient(uint64_t sizeInBytes, uint64_t alignment)
	{
		const uint64_t size{ sizeInBytes > 0 ? sizeInBytes : 1 };
		void* const memory{ Memory::Allocate(size, alignment > 0 ? alignment : 256, Memory::Tag::Containers) };
		_transientAllocations[_frameRingIndex].push_back(memory);
		return TransientAllocation{
			.cpuAddress = memory,
			.gpuAddress = (_nextDummyGpuAddress += 65536),
			.srvIndex = 0,
			.offsetInBytes = 0,
		};
	}

	CommandContextNull* DeviceNull::AcquireContext(CommandQueueType queueType)
	{
		const uint8_t q{ static_cast<uint8_t>(queueType) };
		CommandContextNull* context{ nullptr };
		if (!_availableContexts[q].empty())
		{
			context = _availableContexts[q].back();
			_availableContexts[q].pop_back();
		}
		else
		{
			_allContexts.push_back(std::make_unique<CommandContextNull>(*this, queueType));
			context = _allContexts.back().get();
		}
		context->Open();
		return context;
	}

	void DeviceNull::ReturnContext(CommandContextNull* context)
	{
		if (context)
		{
			_availableContexts[static_cast<uint8_t>(context->GetQueueType())].push_back(context);
		}
	}

	std::unique_ptr<SwapChainNull> DeviceNull::CreateSwapChain(const SwapChainDesc& desc)
	{
		auto swapChain{ std::make_unique<SwapChainNull>(*this, desc) };
		if (swapChain->Init() != ResultCode::Success)
		{
			return nullptr;
		}
		return swapChain;
	}

	//----------------------------------------------------------------------
	// エントリポイント
	//----------------------------------------------------------------------

	namespace
	{
		PipelineLibraryStore* g_defaultPipelineLibraryStore{ nullptr }; // Null は使わない(登録だけ受ける)
	}

	void SetDefaultPipelineLibraryStore(PipelineLibraryStore* store) noexcept { g_defaultPipelineLibraryStore = store; }
	PipelineLibraryStore* GetDefaultPipelineLibraryStore() noexcept { return g_defaultPipelineLibraryStore; }

	std::unique_ptr<Device> CreateDevice(const DeviceDesc& desc)
	{
		auto device{ std::make_unique<DeviceNull>() };
		if (device->Init(desc) != ResultCode::Success)
		{
			return nullptr;
		}
		return device;
	}
}
