#include "FenceD3D12.h"
#include "DeviceD3D12.h"

namespace zen::rhi
{
    FenceD3D12::FenceD3D12()
    {
		_fenceCompleteEvent = ::CreateEventExW(nullptr, nullptr, 0, EVENT_ALL_ACCESS);
    }

	FenceD3D12::~FenceD3D12()
	{
		if (_fenceCompleteEvent)
		{
			::CloseHandle(_fenceCompleteEvent);
			_fenceCompleteEvent = nullptr;
		}
	}

	bool FenceD3D12::Init(ID3D12Device* device)
	{
		HRESULT hr{ device->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}
		return true;
	}

	void FenceD3D12::SetEventOnCompletionAndWait(uint64_t fenceValue) const
	{
		HRESULT hr{ _fence->SetEventOnCompletion(fenceValue, _fenceCompleteEvent) };

		[[maybe_unused]] const DWORD result{ ::WaitForSingleObject(_fenceCompleteEvent, INFINITE) };
	}
}