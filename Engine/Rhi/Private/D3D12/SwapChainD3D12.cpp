#include "SwapChainD3D12.h"
#include "AdapterD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "InstanceD3D12.h"
#include "DxgiUtils.h"
#include <d3d12.h>
#include <dxgi1_6.h>

namespace zen
{
	SwapChainD3D12::SwapChainD3D12(AdapterD3D12& adapter)
		: _adapter{ adapter }
	{
	}

	bool SwapChainD3D12::Init(DeviceD3D12& device, const SwapChainDesc& desc)
	{
		IDXGIFactory5* factory{ _adapter.GetInstance().GetFactory()};

		// フルスクリーンボーダーレスウィンドウでティアリングがサポートされているかどうかを確認します。
		BOOL isTearingSupported{ false };
		HRESULT hr{ factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &isTearingSupported, sizeof(isTearingSupported)) };
		_isTearingSupported = SUCCEEDED(hr) && isTearingSupported;

		// https://developer.nvidia.com/blog/advanced-api-performance-swap-chains/
		const DXGI_SWAP_CHAIN_DESC1 swapChainDesc1
		{
			.Width = desc.width,
			.Height = desc.height,
			.Format = DxgiUtils::ToSwapChainDxgiFormat(desc.format),
			.Stereo = false,
			.SampleDesc = {.Count = 1, .Quality = 0},
			.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
			.BufferCount = desc.numBackBuffers,
			.Scaling = DXGI_SCALING_NONE,
			.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
			.AlphaMode = DXGI_ALPHA_MODE_IGNORE,
			.Flags = _isTearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u
		};


		TRefCountPtr<IDXGISwapChain1> swapChain1{};

		hr = factory->CreateSwapChainForHwnd(
			device.GetGraphicsQueue().GetNativeCommandQueue(),
			static_cast<HWND>(desc.windowHandle),
			&swapChainDesc1,
			nullptr,
			nullptr,
			swapChain1.GetInitAddress());

		if (FAILED(hr))
		{
			return false;
		}

		if (_isTearingSupported)
		{
			// https://github.com/microsoft/DirectX-Graphics-Samples/blob/v10.0.19041.0/Samples/Desktop/D3D12Fullscreen/src/D3D12Fullscreen.cpp#L141-L142
			// ティアリングサポートが有効になっている場合、ALT + Enter キーの押下は、
			// SetFullscreenState を呼び出して DXGI に処理させるのではなく、ウィンドウメッセージループで処理します。
			factory->MakeWindowAssociation(static_cast<HWND>(desc.windowHandle), DXGI_MWA_NO_ALT_ENTER);
		}

		// Resize内で参照するため、ここで複製する。
		_desc = desc;
		Resize(desc.width, desc.height);

		return true;
	}

	void SwapChainD3D12::Resize(uint32_t width, uint32_t height)
	{
		// @TODO
		// WaitForGpu()を呼び出して、GPUが現在のフレームの処理を完了するのを待ちます。
		// これにより、リソースが使用中でないことが保証され、リサイズ操作中の競合状態を防止します。
		// ただし、WaitForGpu()の実装はまだないため、ここではコメントアウトしておきます。

		for (uint32_t i{ 0 }; i < _desc.numBackBuffers; ++i)
		{
			_backBuffers[i].Reset();
		}
		//	TRefCountPtr<ID3D12Resource> backBufferResource{};

		DXGI_SWAP_CHAIN_DESC desc{};
		_swapChain->GetDesc(&desc);
		//_swapChain->ResizeBuffers(_desc.numBackBuffers, width, height, desc.);

		BOOL fullscreenState;
		_swapChain->GetFullscreenState(&fullscreenState, nullptr);
		_isFullScreen = fullscreenState;

		//	hr = _swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
		//	if (FAILED(hr))
		//	{
		//		// @TODO: hr check
		//		return false;
		//	}
		//	_backBuffers[i] = device.CreateTextureForSwapChain(backBufferResource.Get());
		//}
	}
}