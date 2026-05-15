#pragma once 
#include "TextureD3D12.h"
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>
#include <vector>

namespace zen::rhi
{
	class AdapterD3D12;
	class DeviceD3D12;
	class TextureD3D12;

	/***
	* 排他フルスクリーンはサポートせず、ボーダーレスフルスクリーンのみを使用します。
	*/
	class SwapChainD3D12 final : public SwapChain
	{
	public:
		SwapChainD3D12(DeviceD3D12& device, const SwapChainDesc& desc);

		SwapChainD3D12(const SwapChainD3D12&) = delete;
		SwapChainD3D12& operator=(const SwapChainD3D12&) = delete;

		ResultCode Init();

		bool Resize(uint32_t width, uint32_t height);

		void Present(uint32_t syncInterval) override;
		IDXGISwapChain3* GetDxgiSwapChain() const { return _swapChain.Get(); }

		Texture* GetCurrentBackBuffer() const override
		{
			return _backBuffers[_currentBackBufferIndex].Get();
		}

	private:
		DeviceD3D12& _device;
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
		SwapChainDesc _desc{};
		uint32_t _currentBackBufferIndex{};
		std::vector<TRefCountPtr<TextureD3D12>> _backBuffers{};
	};

	inline void SwapChainD3D12::Present(uint32_t syncInterval)
	{
		const UINT presentFlags{ syncInterval == 0 ? DXGI_PRESENT_ALLOW_TEARING : 0u};
		_swapChain->Present(syncInterval, presentFlags);
		_currentBackBufferIndex = (_currentBackBufferIndex + 1) % _desc.numBackBuffers;
	}
}