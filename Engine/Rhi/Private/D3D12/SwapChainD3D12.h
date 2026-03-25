#pragma once 
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_4.h>
#include <vector>

namespace zen
{
	class AdapterD3D12;
	class DeviceD3D12;
	class TextureD3D12;

	class SwapChainD3D12 final : ISwapChain
	{
	public:
		SwapChainD3D12(const SwapChainD3D12&) = delete;
		SwapChainD3D12& operator=(const SwapChainD3D12&) = delete;

		bool Init(DeviceD3D12& device, const SwapChainDesc& desc);

		void Present(uint32_t syncInterval);
		IDXGISwapChain3* GetSwapChain() const { return _swapChain.Get(); }

		TextureD3D12* GetCurrentBackBuffer() const
		{
			// @TODO: Impl
			return nullptr;
		}

	private:
		AdapterD3D12* _adapter{};
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
		std::vector<TRefCountPtr<TextureD3D12>> _backBuffers{};
	};

	inline void SwapChainD3D12::Present(uint32_t syncInterval)
	{
		// @TODO: DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARINGを指定している場合、syncIntervalに0を指定することで垂直同期を無効にできる。
		_swapChain->Present(syncInterval, 0);
	}
}