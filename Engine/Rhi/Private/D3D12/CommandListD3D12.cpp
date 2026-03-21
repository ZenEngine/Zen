#include "CommandListD3D12.h"
#include <d3d12.h>

namespace zen
{
	void CommandListD3D12::Close()
	{
		_commandList->Close();
	}

	void CommandListD3D12::ClearRenderTarget()
	{
		//_commandList->ClearRenderTargetView();
	}
}

