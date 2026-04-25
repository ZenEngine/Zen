#include "ViewsD3D12.h"
#include "DeviceD3D12.h"

namespace zen
{
	inline bool RenderTargetViewD3D12::Init(ID3D12Resource* resource)
	{
		_device.GetD3D12Device()->CreateRenderTargetView(resource, &_d3d12Desc, _offlineCpuHandle);
		return true;
	}
}

