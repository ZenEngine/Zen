#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include <D3D/AdapterD3D.h>
#include <dxgi1_4.h>

namespace zen
{
	CommandQueueD3D12::CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType)
		: _commandListType{ commandListType }
	{
	}

	void CommandQueueD3D12::Execute()
	{
		//_commandQueue->ExecuteCommandLists();
	}

	DeviceD3D12::DeviceD3D12(AdapterD3D& adapter)
		: _adapter{ adapter }
		, _graphicsQueue{ D3D12_COMMAND_LIST_TYPE_DIRECT }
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
		};

		// D3D12_RESOURCE_STATE_PRESENT
		//swapChainResource->SetName(L"SwapChain BackBuffer 0");

		return nullptr;
	}

	bool DeviceD3D12::Init()
	{
#if ZEN_BUILD_DEBUG
		TRefCountPtr<ID3D12Debug1> debugInterface{};
		if (SUCCEEDED(::D3D12GetDebugInterface(IID_PPV_ARGS(debugInterface.GetInitAddress()))))
		{
			debugInterface->EnableDebugLayer();
		}
#endif

		// @TODO: FeatureLevelは12_2を指定しているが、12_1や11_0などもサポートする必要がある。
		D3D12CreateDevice(_adapter.GetAdapter(), D3D_FEATURE_LEVEL_12_2, IID_PPV_ARGS(_device.GetInitAddress()));

		return false;
	}
}

