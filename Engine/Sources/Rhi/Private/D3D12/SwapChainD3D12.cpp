#include <ZnRhi/D3D12/SwapChainD3D12.h>
#include <ZnRhi/D3D12/DeviceD3D12.h>
#include "ConvertersD3D12.h"
#include <d3d12.h>
#include <cwchar>

namespace zen::rhi
{
	namespace
	{
		[[nodiscard]] DXGI_COLOR_SPACE_TYPE ToDxgiColorSpace(const SwapChainColorSpace colorSpace) noexcept
		{
			switch (colorSpace)
			{
			case SwapChainColorSpace::ScRgb: return DXGI_COLOR_SPACE_RGB_FULL_G10_NONE_P709;
			case SwapChainColorSpace::Hdr10: return DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
			case SwapChainColorSpace::Srgb:
			default:                         return DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709;
			}
		}

		[[nodiscard]] TextureFormat BackBufferFormatFor(const SwapChainColorSpace colorSpace, const TextureFormat sdrFormat) noexcept
		{
			switch (colorSpace)
			{
			case SwapChainColorSpace::ScRgb: return TextureFormat::R16G16B16A16_Float;
			case SwapChainColorSpace::Hdr10: return TextureFormat::R10G10B10A2_Unorm;
			case SwapChainColorSpace::Srgb:
			default:                         return sdrFormat;
			}
		}

		// OS の「SDR コンテンツの明るさ」(nits)。GDI のデバイス名(DXGI_OUTPUT_DESC1::DeviceName)で表示パスを探す。取れなければ 0。
		[[nodiscard]] float QuerySdrWhiteNits(const wchar_t* gdiDeviceName)
		{
			UINT32 pathCount{ 0 };
			UINT32 modeCount{ 0 };
			if (::GetDisplayConfigBufferSizes(QDC_ONLY_ACTIVE_PATHS, &pathCount, &modeCount) != ERROR_SUCCESS || pathCount == 0)
			{
				return 0.0f;
			}
			std::vector<DISPLAYCONFIG_PATH_INFO> paths(pathCount);
			std::vector<DISPLAYCONFIG_MODE_INFO> modes(modeCount);
			if (::QueryDisplayConfig(QDC_ONLY_ACTIVE_PATHS, &pathCount, paths.data(), &modeCount, modes.data(), nullptr) != ERROR_SUCCESS)
			{
				return 0.0f;
			}
			for (uint32_t i{ 0 }; i < pathCount; ++i)
			{
				const DISPLAYCONFIG_PATH_INFO& path{ paths[i] };
				DISPLAYCONFIG_SOURCE_DEVICE_NAME sourceName{};
				sourceName.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SOURCE_NAME;
				sourceName.header.size = sizeof(sourceName);
				sourceName.header.adapterId = path.sourceInfo.adapterId;
				sourceName.header.id = path.sourceInfo.id;
				if (::DisplayConfigGetDeviceInfo(&sourceName.header) != ERROR_SUCCESS
					|| std::wcscmp(sourceName.viewGdiDeviceName, gdiDeviceName) != 0)
				{
					continue;
				}
				DISPLAYCONFIG_SDR_WHITE_LEVEL whiteLevel{};
				whiteLevel.header.type = DISPLAYCONFIG_DEVICE_INFO_GET_SDR_WHITE_LEVEL;
				whiteLevel.header.size = sizeof(whiteLevel);
				whiteLevel.header.adapterId = path.targetInfo.adapterId;
				whiteLevel.header.id = path.targetInfo.id;
				if (::DisplayConfigGetDeviceInfo(&whiteLevel.header) != ERROR_SUCCESS)
				{
					return 0.0f;
				}
				// SDRWhiteLevel は「80 nits に対する倍率 × 1000」(1000 = 80 nits)。
				return static_cast<float>(whiteLevel.SDRWhiteLevel) / 1000.0f * 80.0f;
			}
			return 0.0f;
		}
	}

	SwapChainD3D12::SwapChainD3D12(DeviceD3D12& device, const SwapChainDesc& desc)
		: _device{ device }
		, _desc{ desc }
		, _sdrFormat{ desc.format }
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

		// 形式は _desc.format(SetColorSpace が色空間と組で決める。既定は生成時の形式のまま)。
		DXGI_SWAP_CHAIN_DESC currentDesc{};
		_swapChain->GetDesc(&currentDesc);
		const HRESULT hr{ _swapChain->ResizeBuffers(_desc.numBackBuffers, width, height, d3d12::ToSwapChainFormat(_desc.format), currentDesc.Flags) };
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

		// 色空間はバッファの作り直しごとに指定し直す。受け付けない組は sRGB の形式で作り直す(ApplyColorSpace)。
		if (!ApplyColorSpace())
		{
			return false;
		}

		_backBuffers.resize(_desc.numBackBuffers);
		for (uint32_t i{ 0 }; i < _desc.numBackBuffers; ++i)
		{
			TRefCountPtr<ID3D12Resource> backBufferResource{};
			if (FAILED(_swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()))))
			{
				// 取得済みのバッファを手放して配列を空にする = IsDrawable() が false(無効ハンドルを含む配列を残さない)。
				ReleaseBackBuffers();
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

	bool SwapChainD3D12::ApplyColorSpace()
	{
		const DXGI_COLOR_SPACE_TYPE dxgiColorSpace{ ToDxgiColorSpace(_colorSpace) };
		UINT support{ 0 };
		if (SUCCEEDED(_swapChain->CheckColorSpaceSupport(dxgiColorSpace, &support))
			&& (support & DXGI_SWAP_CHAIN_COLOR_SPACE_SUPPORT_FLAG_PRESENT) != 0
			&& SUCCEEDED(_swapChain->SetColorSpace1(dxgiColorSpace)))
		{
			return true;
		}
		if (_colorSpace == SwapChainColorSpace::Srgb)
		{
			return true; // sRGB は指定できなくても既定の解釈で正しく表示される
		}
		// 受け付けない: sRGB の形式でバッファを作り直す(呼び出し側 SetColorSpace が false を返す)。
		_colorSpace = SwapChainColorSpace::Srgb;
		_desc.format = _sdrFormat;
		DXGI_SWAP_CHAIN_DESC currentDesc{};
		_swapChain->GetDesc(&currentDesc);
		if (FAILED(_swapChain->ResizeBuffers(_desc.numBackBuffers, _desc.width, _desc.height,
			d3d12::ToSwapChainFormat(_desc.format), currentDesc.Flags)))
		{
			_device.CheckDeviceRemoved();
			ZEN_ASSERT_NOENTRY();
			return false;
		}
		(void)_swapChain->SetColorSpace1(DXGI_COLOR_SPACE_RGB_FULL_G22_NONE_P709);
		return true;
	}

	bool SwapChainD3D12::SetColorSpace(const SwapChainColorSpace colorSpace)
	{
		if (colorSpace == _colorSpace)
		{
			return true;
		}
		_colorSpace = colorSpace;
		_desc.format = BackBufferFormatFor(colorSpace, _sdrFormat);
		if (_desc.width == 0 || _desc.height == 0)
		{
			return true; // 最小化中: 次の Resize で適用(受け付けなければそこで sRGB へ戻る)
		}
		const bool resized{ Resize(_desc.width, _desc.height) };
		return resized && _colorSpace == colorSpace;
	}

	bool SwapChainD3D12::SetSdrFormat(const TextureFormat format)
	{
		if (!IsSdrSwapChainFormat(format))
		{
			return false;
		}
		if (format == _sdrFormat)
		{
			return true;
		}
		_sdrFormat = format;
		if (_colorSpace != SwapChainColorSpace::Srgb)
		{
			return true; // HDR の間は形式を変えない(Srgb へ戻るときに使う)
		}
		_desc.format = format;
		if (_desc.width == 0 || _desc.height == 0)
		{
			return true; // 最小化中: 次の Resize で適用
		}
		return Resize(_desc.width, _desc.height);
	}

	bool SwapChainD3D12::RefreshDisplayInfo()
	{
		const HWND window{ static_cast<HWND>(_desc.windowHandle) };
		const HMONITOR monitor{ ::MonitorFromWindow(window, MONITOR_DEFAULTTONEAREST) };

		// デバイスのファクトリはアダプタ/出力の構成が変わると古くなる(IsCurrent = FALSE)。列挙は作り直した方で行う。
		IDXGIFactory6* factory{ _displayFactory.Get() != nullptr ? _displayFactory.Get() : _device.GetDxgiFactory() };
		bool factoryRenewed{ false };
		if (!factory->IsCurrent())
		{
			if (FAILED(::CreateDXGIFactory2(0, IID_PPV_ARGS(_displayFactory.GetInitAddress()))))
			{
				return false;
			}
			factory = _displayFactory.Get();
			factoryRenewed = true;
		}

		DisplayInfo info{ _displayInfo };
		if (monitor != _displayMonitor || factoryRenewed || !_displayInfo.valid)
		{
			info = DisplayInfo{};
			_displayDeviceName[0] = L'\0';
			TRefCountPtr<IDXGIAdapter1> adapter{};
			for (UINT adapterIndex{ 0 }; !info.valid && factory->EnumAdapters1(adapterIndex, adapter.GetInitAddress()) != DXGI_ERROR_NOT_FOUND; ++adapterIndex)
			{
				TRefCountPtr<IDXGIOutput> output{};
				for (UINT outputIndex{ 0 }; adapter->EnumOutputs(outputIndex, output.GetInitAddress()) != DXGI_ERROR_NOT_FOUND; ++outputIndex)
				{
					TRefCountPtr<IDXGIOutput6> output6{};
					DXGI_OUTPUT_DESC1 desc{};
					if (FAILED(output->QueryInterface(IID_PPV_ARGS(output6.GetInitAddress()))) || FAILED(output6->GetDesc1(&desc))
						|| desc.Monitor != monitor)
					{
						continue;
					}
					info.valid = true;
					info.hdrEnabled = desc.ColorSpace == DXGI_COLOR_SPACE_RGB_FULL_G2084_NONE_P2020;
					info.minLuminanceNits = desc.MinLuminance;
					info.maxLuminanceNits = desc.MaxLuminance;
					info.maxFullFrameLuminanceNits = desc.MaxFullFrameLuminance;
					(void)::wcsncpy_s(_displayDeviceName, desc.DeviceName, _TRUNCATE);
					break;
				}
			}
			_displayMonitor = monitor;
			_sdrWhiteQueried = false; // ディスプレイが変わった = 白レベルも読み直す
		}

		// SDR 白レベルは OS 設定のスライダーで変わる(通知は無い)= 1 秒ごとに読み直す。
		if (info.valid && (!_sdrWhiteQueried || _lastSdrWhiteQuery.ElapsedAsSeconds() >= 1.0))
		{
			info.sdrWhiteNits = QuerySdrWhiteNits(_displayDeviceName);
			_lastSdrWhiteQuery = PlatformInstant::Now();
			_sdrWhiteQueried = true;
		}

		const bool changed{ !(info == _displayInfo) };
		_displayInfo = info;
		return changed;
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
