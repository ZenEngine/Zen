#include "DeviceD3D12.h"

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

	bool DeviceD3D12::CreateTextureForSwapChain(ID3D12Resource* swapChainResource)
	{
		const D3D12_RESOURCE_DESC resourceDesc{ swapChainResource->GetDesc() };
		const TextureDesc textureDesc
		{
			// @TODO
		};

		// D3D12_RESOURCE_STATE_PRESENT
		//swapChainResource->SetName(L"SwapChain BackBuffer 0");

		return false;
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

		return false;
	}
}

