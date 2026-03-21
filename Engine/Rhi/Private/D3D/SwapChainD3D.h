#pragma once 
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_4.h>

namespace zen
{
	class DeviceD3D12;
	class SwapChainD3D final : ISwapChain
	{
	public:
		SwapChainD3D(const SwapChainD3D&) = delete;
		SwapChainD3D& operator=(const SwapChainD3D&) = delete;

		bool Init(DeviceD3D12& device, const SwapChainDesc& desc);

		IDXGISwapChain3* GetSwapChain() const { return _swapChain.Get(); }



	private:
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
	};
}