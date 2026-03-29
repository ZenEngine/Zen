#include "TextureD3D12.h"
#include "DeviceD3D12.h"

namespace zen
{
	TextureD3D12::TextureD3D12(DeviceD3D12& device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle, D3D12_RESOURCE_STATES initialState)
		: _device{ device }
		, _resource{ resource, false }
		, _rtvHandle{ rtvHandle }
		, _currentState{ initialState }
	{
	}

	IDevice* TextureD3D12::GetDevice() const
	{
		return &_device;
	}
}

