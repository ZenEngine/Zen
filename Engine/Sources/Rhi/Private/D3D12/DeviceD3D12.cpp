#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "AdapterD3D12.h"
#include "CommandListD3D12.h"
#include "FenceD3D12.h"
#include "SwapChainD3D12.h"
#include <dxgi1_6.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Containers/InplaceVector.h>
#include <ZnCore/NarrowCast.h>

namespace zen::rhi
{
	namespace
	{
		inline TextureDimension ToTextureDimension(D3D12_RESOURCE_DIMENSION resourceDimension)
		{
			ZEN_EXPECTS(resourceDimension != D3D12_RESOURCE_DIMENSION_BUFFER);
			ZEN_EXPECTS(resourceDimension != D3D12_RESOURCE_DIMENSION_UNKNOWN);
			switch (resourceDimension)
			{
			case D3D12_RESOURCE_DIMENSION_TEXTURE1D:
				return TextureDimension::Texture1D;
			case D3D12_RESOURCE_DIMENSION_TEXTURE2D:
				return TextureDimension::Texture2D;
			case D3D12_RESOURCE_DIMENSION_TEXTURE3D:
				return TextureDimension::Texture3D;
			default:
				return TextureDimension::Texture2D;
			}
		}
	}

	CommandQueueD3D12::CommandQueueD3D12(DeviceD3D12& device, CommandQueueType commandQueueType)
		: _device{ device }
		, _commandQueueType{ commandQueueType }
		, _fence{}
	{
	}

	SyncPoint CommandQueueD3D12::SubmitBatch(std::span<CommandContext*> commandContexts)
	{
		SubmissionPayloadD3D12 payload{};

		InplaceVector<ID3D12CommandList*, 128> d3d12CommandLists;

		for (CommandContext* const cmdContext : commandContexts)
		{
			CommandContextD3D12* const cmdContextD3D12{ ResourceCast(cmdContext) };
			RecordedContextD3D12 recordedContextD3D12{ cmdContextD3D12->FinalizeForSubmit() };

			// CommandAllocatorは、サブミットしてからGPUが完了するまで返却できないため、
			// CommandAllocatorをSubmissionPayloadD3D12に登録して、CommandQueueD3D12::ProcessSubmissionQueueで返却します。
			d3d12CommandLists.push_back(recordedContextD3D12.d3d12CommandList);
			payload.AddCommandAllocator(recordedContextD3D12.commandAllocator);
		}

		_commandQueue->ExecuteCommandLists(NarrowCast<uint32_t>(d3d12CommandLists.size()), d3d12CommandLists.data());
		
		for (const CommandContext* const cmdContext : commandContexts)
		{
			 const CommandContextD3D12* const cmdContextD3D12 = ResourceCast(cmdContext);
			 if (cmdContextD3D12)
			 {
				 // CommandListはすぐにリセットして再利用できるため、CommandAllocatorと異なり、CommandListはサブミット後すぐに返却します。
				 // 
				 // ID3D12CommandAllocator::Reset とは異なり、コマンド リストの実行中にID3D12GraphicsCommandList::Reset を呼び出すことができます。
				 // https://learn.microsoft.com/ja-jp/windows/win32/api/d3d12/nf-d3d12-id3d12graphicscommandlist-reset
				 _device.ReturnCommandList(cmdContextD3D12->GetCommandList());
			 }
		}

		const uint64_t fenceValue{ Signal() };
		_inFlightSubmissions.emplace_back(InFlightSubmission
			{
				.fenceValue = fenceValue,
				.payload = std::move(payload)
			});

		return SyncPoint{ .fenceValue = fenceValue };
	}

	CommandAllocatorD3D12* CommandQueueD3D12::RentAllocator()
	{
		return _allocatorPool.Rent(_device, _commandQueueType);
	}

	void CommandQueueD3D12::ReturnAllocator(CommandAllocatorD3D12* allocator)
	{
		_allocatorPool.Return(allocator);
	}

	CommandListD3D12* CommandQueueD3D12::RentCommandList()
	{
		return _commandListPool.Rent(_device, _commandQueueType);
	}

	void CommandQueueD3D12::ReturnCommandList(CommandListD3D12* commandList)
	{
		_commandListPool.Return(commandList);
	}

	void CommandQueueD3D12::WaitForFenceValueOnCpu(uint64_t fenceValue)
	{
		if (IsFenceComplete(fenceValue))
		{
			return;
		}
		_fence.SetEventOnCompletionAndWait(fenceValue);
	}

	bool CommandQueueD3D12::IsFenceComplete(uint64_t fenceValue)
	{
		if (fenceValue > _lastCompletedFenceValue)
		{
			_lastCompletedFenceValue = (std::max)( _lastCompletedFenceValue,_fence.GetCompletedValue());
		}
		return fenceValue <= _lastCompletedFenceValue;
	}

	void CommandQueueD3D12::ProcessSubmissionQueue()
	{
		const uint64_t completedFenceValue{ _fence.GetCompletedValue() };

		while (!_inFlightSubmissions.empty() && _inFlightSubmissions.front().fenceValue <= completedFenceValue)
		{
			_inFlightSubmissions.front().payload.Recycle(*this);
			_inFlightSubmissions.pop_front();
		}
	}

	uint64_t CommandQueueD3D12::Signal()
	{
		const uint64_t fenceValue{ _nextFenceValue++ };
		_commandQueue->Signal(_fence.GetD3D12Fence(), fenceValue);
		_lastSubmittedFenceValue = fenceValue;
		return fenceValue;
	}

	void CommandQueueD3D12::WaitIdle()
	{
		const uint64_t fenceValue{ Signal() };
		WaitForFenceValueOnCpu(fenceValue);
	}

	bool CommandQueueD3D12::Initialize()
	{
		ID3D12Device* d3d12Device{ _device.GetD3D12Device() };

		const D3D12_COMMAND_QUEUE_DESC d3d12QueueDesc
		{
			.Type = ToD3D12CommandListType(_commandQueueType),
			.Priority = D3D12_COMMAND_QUEUE_PRIORITY_NORMAL,
			.Flags = D3D12_COMMAND_QUEUE_FLAG_NONE,
			.NodeMask = 0
		};

		// @TODO : HRESULT
		HRESULT hr{ d3d12Device->CreateCommandQueue(&d3d12QueueDesc, IID_PPV_ARGS(_commandQueue.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}

		if (!_fence.Init(d3d12Device))
		{
			return false;
		}

		return true;
	}

	DeviceD3D12::DeviceD3D12(AdapterD3D12& adapter)
		: _adapter{ adapter }
		, _queues{ { *this, CommandQueueType::Graphics }, { *this, CommandQueueType::Compute }, { *this, CommandQueueType::Copy } }
		, _rtvDescriptorHeap{ D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 100, 0 }
	{
	}

	void DeviceD3D12::DeferredDeletionQueue::Enqueue(DeviceD3D12& device, DeviceResource* resource)
	{
		if (resource == nullptr)
		{
			return;
		}

		PendingResource pendingResource{ .resource = resource };
		for (uint8_t queueIndex{ 0 }; queueIndex < static_cast<uint8_t>(CommandQueueType::Count); ++queueIndex)
		{
			CommandQueueD3D12& queue{ device.GetCommandQueue(static_cast<CommandQueueType>(queueIndex)) };
			pendingResource.fenceValues[queueIndex] = queue.GetLastSubmittedFenceValue();
		}

		std::lock_guard<std::mutex> lock{ _mutex };
		_resourcesToDelete.push_back(pendingResource);
	}

	void DeviceD3D12::DeferredDeletionQueue::Purge(DeviceD3D12& device)
	{
		std::vector<PendingResource> resourcesToDeleteNow{};
		{
			std::lock_guard<std::mutex> lock{ _mutex };
			for (auto it = _resourcesToDelete.begin(); it != _resourcesToDelete.end();)
			{
				bool canDelete{ true };
				for (uint8_t queueIndex{ 0 }; queueIndex < static_cast<uint8_t>(CommandQueueType::Count); ++queueIndex)
				{
					CommandQueueD3D12& queue{ device.GetCommandQueue(static_cast<CommandQueueType>(queueIndex)) };
					if (!queue.IsFenceCompleteValue(it->fenceValues[queueIndex]))
					{
						canDelete = false;
						break;
					}
				}

				if (canDelete)
				{
					resourcesToDeleteNow.push_back(*it);
					it = _resourcesToDelete.erase(it);
				}
				else
				{
					++it;
				}
			}
		}

		for (const PendingResource& pendingResource : resourcesToDeleteNow)
		{
			delete pendingResource.resource;
		}
	}

	std::unique_ptr<SwapChain> DeviceD3D12::CreateSwapChainImpl(const SwapChainDesc& desc)
	{
		std::unique_ptr<SwapChainD3D12> swapChain{ std::make_unique<SwapChainD3D12>(*this, desc) };
		_adapter.GetInstance();
		return swapChain->Init() ? std::move(swapChain) : nullptr;
	}

	bool DeviceD3D12::CreateGraphicsPipeline(std::span<std::byte> vertexShaderIR, std::span<std::byte> pixelShaderIR, const RasterDesc& desc, Pipeline** pipeline)
	{
		D3D12_ROOT_SIGNATURE_DESC rootDesc
		{
		};
		// D3D12SerializeRootSignature
		//_device->CreateRootSignature();
		//D3D12_GRAPHICS_PIPELINE_STATE_DESC desc
		//{

		//};
		//_device->CreateGraphicsPipelineState();
		return false;
	}

	CommandContext DeviceD3D12::RentCommandContext(CommandQueueType queueType)
	{
		return{};
	}

	CommandAllocatorD3D12* DeviceD3D12::RentCommandAllocator(CommandQueueType queueType)
	{
		return GetCommandQueue(queueType).RentAllocator();
	}

	void DeviceD3D12::ReturnCommandAllocator(CommandAllocatorD3D12* allocator)
	{
		GetCommandQueue(allocator->GetCommandQueueType()).ReturnAllocator(allocator);
	}

	CommandListD3D12* DeviceD3D12::RentCommandList(CommandAllocatorD3D12* allocator)
	{
		CommandListD3D12* commandList{ GetCommandQueue(allocator->GetCommandQueueType()).RentCommandList() };
		commandList->Reset(allocator);
		return commandList;
	}

	void DeviceD3D12::ReturnCommandList(CommandListD3D12* commandList)
	{
		GetCommandQueue(commandList->GetCommandQueueType()).ReturnCommandList(commandList);
	}

	TRefCountPtr<TextureD3D12> DeviceD3D12::CreateTextureForSwapChain(ID3D12Resource* swapChainResource)
	{
		const D3D12_RESOURCE_DESC resourceDesc{ swapChainResource->GetDesc() };
		const TextureDesc textureDesc
		{
			.width = static_cast<uint32_t>(resourceDesc.Width),
			.height = resourceDesc.Height,
			.depthOrArraySize = resourceDesc.DepthOrArraySize,
			// @TODO: Formatの変換
			.format = TextureFormat::B8G8R8A8_Unorm,
			.numMipLevels = static_cast<uint8_t>(resourceDesc.MipLevels),
			.numSamples = static_cast<uint8_t>(resourceDesc.SampleDesc.Count),
			.dimension = ToTextureDimension(resourceDesc.Dimension),
		};

		TRefCountPtr<TextureD3D12> newTexture{ CreateTextureD3D12(textureDesc) };
		if (!newTexture->InitAsSwapChainTexture(swapChainResource))
		{
			return nullptr;
		}

		return newTexture;
	}

	TRefCountPtr<TextureD3D12> DeviceD3D12::CreateTextureD3D12(const TextureDesc& desc)
	{
		return new TextureD3D12(*this, desc);
	}

	bool DeviceD3D12::Init()
	{
		// @TODO: FeatureLevelは12_2を指定しているが、12_1や11_0などもサポートする必要がある。
		TRefCountPtr<ID3D12Device> device;
		HRESULT hr{ D3D12CreateDevice(_adapter.GetAdapter(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(device.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}

		hr = device->QueryInterface(IID_PPV_ARGS(_device.GetInitAddress()));
		
		if (FAILED(hr))
		{
			return false;
		}

		for (CommandQueueD3D12& queue : _queues)
		{
			if (!queue.Initialize())
			{
				return false;
			}
		}

		if (!_rtvDescriptorHeap.Init(device.Get()))
		{
			return false;
		}

		return true;
	}

	void DeviceD3D12::WaitIdle()
	{
		for (CommandQueueD3D12& queue : _queues)
		{
			queue.WaitIdle();
		}
		_deferredDeletionQueue.Purge(*this);
	}

	void DeviceD3D12::ProcessSubmissionQueue()
	{
		for (CommandQueueD3D12& queue : _queues)
		{
			queue.ProcessSubmissionQueue();
		}
		_deferredDeletionQueue.Purge(*this);
	}

	CommandAllocatorD3D12::CommandAllocatorD3D12(DeviceD3D12& device, CommandQueueType commandQueueType)
		: _device{ device }
		, _commandAllocator{ nullptr }
		, _commandQueueType{ commandQueueType }
	{
		device.GetD3D12Device()->CreateCommandAllocator(ToD3D12CommandListType(commandQueueType), IID_PPV_ARGS(_commandAllocator.GetInitAddress()));
	}

	void SubmissionPayloadD3D12::Recycle(CommandQueueD3D12& commandQueue)
	{
		for (CommandAllocatorD3D12* allocator : _allocatorsToReturn)
		{
			commandQueue.ReturnAllocator(allocator);
		}
	}
}
