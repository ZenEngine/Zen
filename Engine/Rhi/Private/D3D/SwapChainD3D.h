#pragma once 
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_4.h>
#include <ZnRhi/Rhi.h>

namespace zen
{
	class SwapChainD3D final : ISwapChain
	{
	public:
		SwapChainD3D(const SwapChainD3D&) = delete;
		SwapChainD3D& operator=(const SwapChainD3D&) = delete;

		IDXGISwapChain3* GetSwapChain() const { return _swapChain.Get(); }

	private:
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
	};
}