#include "ViewsD3D12.h"
#include "DeviceD3D12.h"

namespace zen::rhi
{
	bool RenderTargetViewD3D12::Init(ID3D12Resource* resource)
	{
		_offlineCpuHandle = _device.GetRtvDescriptorHeap().AllocateHeapSlot(&_descriptorHeapIndex);
		_device.GetD3D12Device()->CreateRenderTargetView(resource, &_d3d12Desc, _offlineCpuHandle);
		return true;
	}

	RenderTargetViewD3D12::~RenderTargetViewD3D12()
	{
		_device.GetRtvDescriptorHeap().FreeHeapSlot(_offlineCpuHandle, _descriptorHeapIndex);
	}
}

