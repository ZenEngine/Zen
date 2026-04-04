#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "AdapterD3D12.h"
#include <dxgi1_6.h>
#include <ZnMinimalCore/AssertionMacros.h>

namespace zen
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

	void CommandQueueD3D12::ExecuteCommandLists(uint32_t numCommandLists, ID3D12CommandList* const* ppCommandLists)
	{
		_commandQueue->ExecuteCommandLists(numCommandLists, ppCommandLists);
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

	TRefCountPtr<TextureD3D12> DeviceD3D12::CreateTextureForSwapChain(ID3D12Resource* swapChainResource) const
	{
		const D3D12_RESOURCE_DESC resourceDesc{ swapChainResource->GetDesc() };
		const TextureDesc textureDesc
		{
			// @TODO: Formatの変換
			.width = static_cast<uint32_t>(resourceDesc.Width),
			.height = resourceDesc.Height,
			.depthOrArraySize = resourceDesc.DepthOrArraySize,
			.numMipLevels = static_cast<uint8_t>(resourceDesc.MipLevels),
			.numSamples = static_cast<uint8_t>(resourceDesc.SampleDesc.Count),
			.dimension = ToTextureDimension(resourceDesc.Dimension),
		};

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
		device.GetDevice()->CreateCommandAllocator(commandListType, IID_PPV_ARGS(_commandAllocator.GetInitAddress()));
	}
}

