#include "SwapChainD3D12.h"
#include "D3D/AdapterD3D.h"
#include "D3D12/DeviceD3D12.h"
#include "D3D12/TextureD3D12.h"
#include <d3d12.h>

namespace zen
{
	namespace
	{
		inline DXGI_FORMAT ToSwapChainDxgiFormat(TextureFormat format)
		{
			// @TODO:
			return DXGI_FORMAT_B8G8R8A8_TYPELESS;
		}
	}

	bool SwapChainD3D12::Init(DeviceD3D12& device, const SwapChainDesc& desc)
	{
		const DXGI_SWAP_CHAIN_DESC1 swapChainDesc1
		{
			.Width = desc.width,
			.Height = desc.height,
			.Format = ToSwapChainDxgiFormat(desc.format),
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

		TRefCountPtr<IDXGISwapChain1> swapChain1{};

		HRESULT hr{ factory->CreateSwapChainForHwnd(
			device.GetGraphicsQueue().GetNativeCommandQueue(),
			static_cast<HWND>(desc.windowHandle),
			&swapChainDesc1,
			nullptr,
			nullptr,
			swapChain1.GetInitAddress()) };

		if (FAILED(hr))
		{
			return false;
		}

		_backBuffers.resize(desc.numBackBuffers);
		for (uint32_t i{ 0 }; i < desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};

			hr = _swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
			if (FAILED(hr))
			{
				// @TODO: hr check
				return false;
			}
			_backBuffers[i] = device.CreateTextureForSwapChain(backBufferResource.Get());
		}
		
		return false;
	}
}