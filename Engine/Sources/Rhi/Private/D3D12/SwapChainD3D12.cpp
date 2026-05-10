#include "SwapChainD3D12.h"
#include "AdapterD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "InstanceD3D12.h"
#include <ZnRhi/DxgiUtils.h>
#include <d3d12.h>
#include <dxgi1_6.h>

namespace zen::rhi
{
	SwapChainD3D12::SwapChainD3D12(DeviceD3D12& device, const SwapChainDesc& desc)
		: _device{ device }
		, _desc{ desc }
	{
	}

	ResultCode SwapChainD3D12::Init()
	{
		IDXGIFactory6* factory{ _device.GetAdapter().GetInstance().GetDxgiFactory() };

		// フルスクリーンボーダーレスウィンドウでティアリングがサポートされているかどうかを確認します。
		BOOL isTearingSupported{ false };
		HRESULT hr{ factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &isTearingSupported, sizeof(isTearingSupported)) };
		if (FAILED(hr) || !isTearingSupported)
		{
			return ResultCode::Failure;
		}

		// https://developer.nvidia.com/blog/advanced-api-performance-swap-chains/
		const DXGI_SWAP_CHAIN_DESC1 swapChainDesc1
		{
			.Width = _desc.width,
			.Height = _desc.height,
			.Format = DxgiUtils::ToSwapChainDxgiFormat(_desc.format),
			.Stereo = false,
			.SampleDesc = {.Count = 1, .Quality = 0},
			.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
			.BufferCount = _desc.numBackBuffers,
			.Scaling = DXGI_SCALING_NONE,
			.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
			.AlphaMode = DXGI_ALPHA_MODE_IGNORE,
			.Flags = DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING
		};


		TRefCountPtr<IDXGISwapChain1> swapChain1{};

		hr = factory->CreateSwapChainForHwnd(
			_device.GetCommandQueue(CommandQueueType::Graphics).GetD3D12CommandQueue(),
			static_cast<HWND>(_desc.windowHandle),
			&swapChainDesc1,
			nullptr,
			nullptr,
			swapChain1.GetInitAddress());

		if (FAILED(hr))
		{
			return ResultCode::Failure;
		}

		hr = swapChain1->QueryInterface(_swapChain.GetInitAddress());

		if (FAILED(hr))
		{
			return ResultCode::Failure;
		}

		// https://github.com/microsoft/DirectX-Graphics-Samples/blob/v10.0.19041.0/Samples/Desktop/D3D12Fullscreen/src/D3D12Fullscreen.cpp#L141-L142
		// ティアリングサポートが有効になっている場合、ALT + Enter キーの押下は、
		// SetFullscreenState を呼び出して DXGI に処理させるのではなく、ウィンドウメッセージループで処理します。
		factory->MakeWindowAssociation(static_cast<HWND>(_desc.windowHandle), DXGI_MWA_NO_ALT_ENTER);

		if (!Resize(_desc.width, _desc.height))
		{
			return ResultCode::Failure;
		}

		return ResultCode::Success;
	}

	bool SwapChainD3D12::Resize(uint32_t width, uint32_t height)
	{
		// @TODO Must
		// バックバッファがGPUで使用中の場合、ResizeBuffersは失敗するため、GPUがアイドル状態になるまで待機します。
		_device.WaitIdle();

		for (size_t i{ 0 }; i < _backBuffers.size(); ++i)
		{
			_backBuffers[i].Reset();
		}
		_backBuffers.resize(_desc.numBackBuffers);

		DXGI_SWAP_CHAIN_DESC desc{};
		_swapChain->GetDesc(&desc);
		HRESULT hr{ _swapChain->ResizeBuffers(_desc.numBackBuffers, width, height, desc.BufferDesc.Format, desc.Flags) };
		if (FAILED(hr))
		{
			return false;
		}

		for (uint32_t i{ 0 }; i < _desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};
			_swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
			_backBuffers[i] = _device.CreateTextureForSwapChain(backBufferResource.Get());
		}

		_currentBackBufferIndex = _swapChain->GetCurrentBackBufferIndex();

		return true;
	}
}