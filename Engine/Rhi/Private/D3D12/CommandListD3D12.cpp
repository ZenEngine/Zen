#include "CommandListD3D12.h"
#include <d3d12.h>

namespace zen
{
	void CommandListD3D12::BeginRenderPass()
	{
		//_commandList->OMSetRenderTargets(); @TODO: ??
		//_commandList->ClearRenderTargetView();
		//_commandList->ClearDepthStencilView();
	}

	void CommandListD3D12::EndRenderPass()
	{
	}

	void CommandListD3D12::Close()
	{
		_commandList->Close();
	}
}

