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

