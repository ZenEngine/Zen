#include "SwapChainD3D.h"
#include "D3D12/DeviceD3D12.h"
#include <d3d12.h>

namespace zen
{
	bool SwapChainD3D::Init(DeviceD3D12& device, const SwapChainDesc& desc)
	{
		for (uint32_t i{ 0 }; i < desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};

			// @TODO: hr check
			_swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
		}
		
		return false;
	}
}