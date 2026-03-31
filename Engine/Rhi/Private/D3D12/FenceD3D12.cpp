#include "FenceD3D12.h"
#include "DeviceD3D12.h"
#include <d3d12.h>

namespace zen 
{
    FenceD3D12::FenceD3D12(DeviceD3D12& device)
    {
		HRESULT hr{ device.GetDevice()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress())) };
		if (FAILED(hr))
		{

		}
		//::CreateEventW(nullptr, );
    }

	FenceD3D12::~FenceD3D12()
	{
		if (_fenceCompleteEvent)
		{
			::CloseHandle(_fenceCompleteEvent);
			_fenceCompleteEvent = nullptr;
		}
	}

	void FenceD3D12::Signal(uint64_t fenceValue)
	{
		//_fence->Signal(fenceValue);
	}

	void FenceD3D12::CpuWait(uint64_t fenceValue)
	{
		_fence->SetEventOnCompletion(fenceValue, _fenceCompleteEvent);
		[[maybe_unused]] const DWORD result { ::WaitForSingleObject(_fenceCompleteEvent, INFINITE) };
	}
}