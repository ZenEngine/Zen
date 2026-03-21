#include "SwapChainD3D12.h"
#include "D3D12/DeviceD3D12.h"
#include <d3d12.h>

namespace zen
{
	bool SwapChainD3D12::Init(DeviceD3D12& device, const SwapChainDesc& desc)
	{
		const DXGI_SWAP_CHAIN_DESC1 swapChainDesc1
		{
			//.Width = desc.width, @TODO:
			//.Height = desc.height, @TODO:
			//.Format = toNativeFormat(desc.format), @TODO: Formatの変換
			.Stereo = false,
			.SampleDesc = {.Count = 1, .Quality = 0},
			.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
			.BufferCount = desc.numBackBuffers,
			.Scaling = DXGI_SCALING_NONE,
			.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
			.AlphaMode = DXGI_ALPHA_MODE_IGNORE,
			//.Flags @TODO: DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
		};

		// @TODO: DXGI_SWAP_CHAIN_FULLSCREEN_DESCを渡すべき？

		IDXGIFactory2* factory{}; // @TODO: AdapterからFactoryを取得する必要がある。
		ID3D12CommandQueue* commandQueue{}; // @TODO: AdapterからCommandQueueを取得する必要がある。

		TRefCountPtr<IDXGISwapChain1> swapChain1{};

		HRESULT hr{ factory->CreateSwapChainForHwnd(
			commandQueue,
			static_cast<HWND>(desc.windowHandle),
			&swapChainDesc1,
			nullptr,
			nullptr,
			swapChain1.GetInitAddress()) };

		if (FAILED(hr))
		{
			return false;
		}

		for (uint32_t i{ 0 }; i < desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};

			// @TODO: hr check
			hr = _swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
		}
		
		return false;
	}
}