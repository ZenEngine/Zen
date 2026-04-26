#include "FenceD3D12.h"
#include "DeviceD3D12.h"
#include <d3d12.h>

namespace zen::rhi
{
    FenceD3D12::FenceD3D12(DeviceD3D12& device)
    {
		_fenceCompleteEvent = ::CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);

		HRESULT hr{ device.GetD3D12Device()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress())) };
		if (FAILED(hr))
		{

		}
    }

	FenceD3D12::~FenceD3D12()
	{
		if (_fenceCompleteEvent)
		{
			::CloseHandle(_fenceCompleteEvent);
			_fenceCompleteEvent = nullptr;
		}
	}

	void FenceD3D12::Signal(CommandQueueD3D12& commandQueue, uint64_t fenceValue)
	{
		commandQueue.GetD3D12CommandQueue()->Signal(_fence.Get(), fenceValue);
	}

	void FenceD3D12::WaitOnCpu(uint64_t fenceValue)
	{
		if (_fence->GetCompletedValue() < fenceValue)
		{
			_fence->SetEventOnCompletion(fenceValue, _fenceCompleteEvent);
			[[maybe_unused]] const DWORD result{ ::WaitForSingleObject(_fenceCompleteEvent, INFINITE) };
		}
	}
}