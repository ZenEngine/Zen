#include "FenceD3D12.h"
#include "DeviceD3D12.h"
#include <ZnMinimalCore/AssertionMacros.h>

namespace zen 
{
	FenceD3D12::~FenceD3D12()
	{
		if (_fenceEvent != nullptr)
		{
			CloseHandle(_fenceEvent);
			_fenceEvent = nullptr;
		}
	}

	bool FenceD3D12::Init(DeviceD3D12& device)
	{
		const HRESULT hr = device.GetDevice()->CreateFence(0, D3D12_FENCE_FLAG_NONE, IID_PPV_ARGS(_fence.GetInitAddress()));
		if (FAILED(hr))
		{
			return false;
		}

		_fenceValue = 0;
		_fenceEvent = CreateEvent(nullptr, FALSE, FALSE, nullptr);
		if (_fenceEvent == nullptr)
		{
			return false;
		}

		return true;
	}

	void FenceD3D12::Signal(CommandQueueD3D12& queue)
	{
		++_fenceValue;
		queue.GetNativeCommandQueue()->Signal(_fence.Get(), _fenceValue);
	}

	void FenceD3D12::WaitForGpu()
	{
		ZEN_EXPECTS(_fence.IsValid());
		ZEN_EXPECTS(_fenceEvent != nullptr);

		if (_fence->GetCompletedValue() < _fenceValue)
		{
			_fence->SetEventOnCompletion(_fenceValue, _fenceEvent);
			WaitForSingleObject(_fenceEvent, INFINITE);
		}
	}
}
