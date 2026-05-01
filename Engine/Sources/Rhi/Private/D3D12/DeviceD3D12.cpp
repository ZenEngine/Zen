#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "AdapterD3D12.h"
#include "CommandListD3D12.h"
#include "FenceD3D12.h"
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

	CommandQueueD3D12::CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType)
		: _commandListType{ commandListType }
	{
	}

	void CommandQueueD3D12::ExecuteCommandLists(std::span<const CommandList*> commandLists)
	{
		InplaceVector<ID3D12CommandList*, 128> d3d12CommandLists;
		for (const CommandList* const cmdList : commandLists)
		{
			const CommandListD3D12* const cmdListD3D12 = ResourceCast(cmdList);
			if (cmdListD3D12)
			{
				d3d12CommandLists.push_back(cmdListD3D12->GetD3D12CommandList());
			}
			else
			{
				ZEN_ASSERT_NOENTRY();
			}
		}
		_commandQueue->ExecuteCommandLists(NarrowCast<uint32_t>(d3d12CommandLists.size()), d3d12CommandLists.data());
	}

	ID3D12CommandAllocator* CommandQueueD3D12::ObtainAllocator()
	{
		return nullptr;
	}

	DeviceD3D12::DeviceD3D12(AdapterD3D12& adapter)
		: _adapter{ adapter }
		, _graphicsQueue{ D3D12_COMMAND_LIST_TYPE_DIRECT }
		, _rtvDescriptorHeap{ _device.Get(), D3D12_DESCRIPTOR_HEAP_TYPE_RTV, 100, 0 }
	{
	}

	bool DeviceD3D12::CreateCommandList(CommandList** commandList)
	{
		return false;
	}

	bool DeviceD3D12::CreateTimelineSemaphore(TimelineSemaphore** semaphore)
	{
		FenceD3D12* instance{ new FenceD3D12(*this) };
		if (semaphore)
		{
			*semaphore = instance;
			return true;
		}
		return false;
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

	CommandListD3D12* DeviceD3D12::RentCommandList()
	{
		return nullptr;
	}

	TRefCountPtr<TextureD3D12> DeviceD3D12::CreateTextureForSwapChain(ID3D12Resource* swapChainResource) const
	{
		const D3D12_RESOURCE_DESC resourceDesc{ swapChainResource->GetDesc() };
		const TextureDesc textureDesc
		{
			.width = static_cast<uint32_t>(resourceDesc.Width),
			.height = resourceDesc.Height,
			.depthOrArraySize = resourceDesc.DepthOrArraySize,
			// @TODO: Formatの変換
			.numMipLevels = static_cast<uint8_t>(resourceDesc.MipLevels),
			.numSamples = static_cast<uint8_t>(resourceDesc.SampleDesc.Count),
			.dimension = ToTextureDimension(resourceDesc.Dimension),
		};

		TextureD3D12* texture{};

		const D3D12_RENDER_TARGET_VIEW_DESC rtvDesc
		{
			.Format = resourceDesc.Format,
			.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D,
			.Texture2D{.MipSlice = 0 }
		};

		texture->EmplaceRtv(rtvDesc, 0);

		// D3D12_RESOURCE_STATE_PRESENT
		//swapChainResource->SetName(L"SwapChain BackBuffer 0");

		return nullptr;
	}

	bool DeviceD3D12::Init()
	{
		// @TODO: FeatureLevelは12_2を指定しているが、12_1や11_0などもサポートする必要がある。
		D3D12CreateDevice(_adapter.GetAdapter(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(_device.GetInitAddress()));

		return false;
	}

	void DeviceD3D12::WaitIdle()
	{
		// @TODO:
	}

	CommandAllocatorD3D12::CommandAllocatorD3D12(DeviceD3D12& device, D3D12_COMMAND_LIST_TYPE commandListType)
		: _device{ device }
		, _commandAllocator{ nullptr }
		, _commandListType{ commandListType }
	{
		device.GetD3D12Device()->CreateCommandAllocator(commandListType, IID_PPV_ARGS(_commandAllocator.GetInitAddress()));
	}

	ID3D12CommandAllocator* CommandAllocatorPool::ObtainAllocator(uint64_t completedFenceValue)
	{
		std::lock_guard<std::mutex> lock{ _allocatorMutex };

		ID3D12CommandAllocator* allocator{ nullptr };
		return allocator;
	}
}

