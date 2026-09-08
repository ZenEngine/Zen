#include <ZnRhi/D3D12/SwapChainD3D12.h>
#include <ZnRhi/D3D12/DeviceD3D12.h>
#include "ConvertersD3D12.h"
#include <d3d12.h>

namespace zen::rhi
{
	SwapChainD3D12::SwapChainD3D12(DeviceD3D12& device, const SwapChainDesc& desc)
		: _device{ device }
		, _desc{ desc }
	{
	}

	SwapChainD3D12::~SwapChainD3D12()
	{
		// Resizeと同じイディオム: 遅延破棄キューへ投入してからWaitIdleで解放を確定させる。
		ReleaseBackBuffers();
		_device.WaitIdle();

		if (_frameLatencyWaitable)
		{
			::CloseHandle(_frameLatencyWaitable);
			_frameLatencyWaitable = nullptr;
		}
	}

	ResultCode SwapChainD3D12::Init()
	{
		IDXGIFactory6* factory{ _device.GetDxgiFactory() };

		// フルスクリーンボーダーレスウィンドウでティアリングがサポートされているかどうかを確認します。
		BOOL isTearingSupported{ false };
		HRESULT hr{ factory->CheckFeatureSupport(DXGI_FEATURE_PRESENT_ALLOW_TEARING, &isTearingSupported, sizeof(isTearingSupported)) };
		if (FAILED(hr) || !isTearingSupported)
		{
			return ResultCode::Failure;
		}

		// https://developer.nvidia.com/blog/advanced-api-performance-swap-chains/
		// FRAME_LATENCY_WAITABLE: CPUの待ちをフレーム先頭の一定ゲートに集約してペーシングを均す。
		// ペーシングゲートはプロセスで 1 本(メインのみ)。追加ウィンドウは非 waitable(SwapChainDesc 参照)。
		UINT flags{ DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING };
		if (_desc.waitable)
		{
			flags |= DXGI_SWAP_CHAIN_FLAG_FRAME_LATENCY_WAITABLE_OBJECT;
		}
		const DXGI_SWAP_CHAIN_DESC1 swapChainDesc1
		{
			.Width = _desc.width,
			.Height = _desc.height,
			.Format = d3d12::ToSwapChainFormat(_desc.format),
			.Stereo = false,
			.SampleDesc = {.Count = 1, .Quality = 0 },
			.BufferUsage = DXGI_USAGE_RENDER_TARGET_OUTPUT,
			.BufferCount = _desc.numBackBuffers,
			.Scaling = DXGI_SCALING_NONE,
			.SwapEffect = DXGI_SWAP_EFFECT_FLIP_DISCARD,
			.AlphaMode = DXGI_ALPHA_MODE_IGNORE,
			.Flags = flags
		};

		TRefCountPtr<IDXGISwapChain1> swapChain1{};
		hr = factory->CreateSwapChainForHwnd(
			_device.GetQueue(CommandQueueType::Graphics).GetD3D12CommandQueue(),
			static_cast<HWND>(_desc.windowHandle),
			&swapChainDesc1,
			nullptr,
			nullptr,
			swapChain1.GetInitAddress());

		if (FAILED(hr))
		{
			return ResultCode::Failure;
		}

		if (FAILED(swapChain1->QueryInterface(_swapChain.GetInitAddress())))
		{
			return ResultCode::Failure;
		}

		// 待機可能オブジェクトを取得し、許容フレーム遅延を設定する(低遅延・均等ペーシング)。
		// 非 waitable のときは取得しない=WaitForFrameLatency は no-op(既存の null ガード)。
		if (_desc.waitable)
		{
			_swapChain->SetMaximumFrameLatency(_desc.numBackBuffers >= 3 ? 2u : 1u);
			_frameLatencyWaitable = _swapChain->GetFrameLatencyWaitableObject();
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
		// バックバッファの解放(遅延破棄キューへの投入)を先に行ってからWaitIdleを呼ぶ。
		// WaitIdleの契約(戻った時点で遅延破棄キューが空)により、ResizeBuffersの時点で
		// バックバッファへのアプリ側参照が確実に消えている。
		ReleaseBackBuffers();
		_device.WaitIdle();

		// 0 寸法(最小化等)は「描画不可」として扱い、ResizeBuffers は呼ばない(DXGI の 0 は「窓サイズに合わせる」
		// 意味だが最小化中のクライアント領域も 0 で失敗する)。次に非 0 で Resize されるまで IsDrawable()=false。
		// NoGraphicsAPI の acquire が描画可能な寸法が無いと空フレームを返す契約と同形。
		if (width == 0 || height == 0)
		{
			_desc.width = width;
			_desc.height = height;
			_currentBackBufferIndex = 0;
			return true;
		}

		DXGI_SWAP_CHAIN_DESC currentDesc{};
		_swapChain->GetDesc(&currentDesc);
		const HRESULT hr{ _swapChain->ResizeBuffers(_desc.numBackBuffers, width, height, currentDesc.BufferDesc.Format, currentDesc.Flags) };
		if (FAILED(hr))
		{
			// デバイスロストならDREDレポートを書いて終了する(戻ってこない)。
			// それ以外の失敗(参照リーク等)は契約違反なので即座に検出する。
			_device.CheckDeviceRemoved();
			ZEN_ASSERT_NOENTRY();
			return false;
		}
		_desc.width = width;
		_desc.height = height;

		_backBuffers.resize(_desc.numBackBuffers);
		for (uint32_t i{ 0 }; i < _desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};
			if (FAILED(_swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()))))
			{
				return false;
			}
			_backBuffers[i] = _device.RegisterSwapChainTexture(backBufferResource.Get(), _desc.format);
		}

		_currentBackBufferIndex = _swapChain->GetCurrentBackBufferIndex();
		return true;
	}

	void SwapChainD3D12::Present(uint32_t syncInterval)
	{
		if (!IsDrawable())
		{
			return; // 0 寸法(最小化)中は提示するものが無い
		}
		const UINT presentFlags{ syncInterval == 0 ? DXGI_PRESENT_ALLOW_TEARING : 0u };
		const HRESULT hr{ _swapChain->Present(syncInterval, presentFlags) };
		if (FAILED(hr))
		{
			// デバイスロストならDREDレポートを書いて終了する(戻ってこない)。
			_device.CheckDeviceRemoved();
		}
		_currentBackBufferIndex = _swapChain->GetCurrentBackBufferIndex();
	}

	void SwapChainD3D12::WaitForFrameLatency()
	{
		if (_frameLatencyWaitable)
		{
			// 前フレームの提示余地が空くまで待つ(タイムアウトは保険。通常はvblank周期で返る)。
			::WaitForSingleObjectEx(_frameLatencyWaitable, 1000, true);
		}
	}

	void SwapChainD3D12::ReleaseBackBuffers()
	{
		for (const TextureHandle backBuffer : _backBuffers)
		{
			if (backBuffer.IsValid())
			{
				_device.DestroyTexture(backBuffer);
			}
		}
		_backBuffers.clear();
	}
}
