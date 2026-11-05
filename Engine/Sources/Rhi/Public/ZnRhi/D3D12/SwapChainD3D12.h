#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnCore/Hal/PlatformInstant.h>
#include <dxgi1_6.h>
#include <vector>

namespace zen::rhi
{
	class DeviceD3D12;

	/**
	* スワップチェーン。排他フルスクリーンはサポートせず、ボーダーレスフルスクリーンのみを使用する。
	* バックバッファはTextureHandleとして取得し、Present前にPipelineAccess::Presentへのレイアウト遷移が必要。
	*/
	class ZNRHI_API SwapChainD3D12 final
	{
	public:
		SwapChainD3D12(DeviceD3D12& device, const SwapChainDesc& desc);
		~SwapChainD3D12();

		SwapChainD3D12(const SwapChainD3D12&) = delete;
		SwapChainD3D12& operator=(const SwapChainD3D12&) = delete;

		ResultCode Init();

		/**
		* バックバッファを作り直す。width/height のどちらかが 0(最小化等)のときはバックバッファを解放して
		* **描画不可**状態になる(ResizeBuffers は呼ばない)。以後 IsDrawable() が false を返し、Present は no-op、
		* GetCurrentBackBuffer は無効ハンドルを返す。呼び側はフレーム先頭で IsDrawable を見て描画をスキップする。
		*/
		bool Resize(uint32_t width, uint32_t height);
		/** 描画不可(0 寸法)なら何もしない。 */
		void Present(uint32_t syncInterval);

		/** バックバッファが存在し描けるか(0 寸法の窓は false)。 */
		[[nodiscard]] bool IsDrawable() const noexcept { return !_backBuffers.empty(); }

		/**
		* フレーム生成の先頭で呼ぶ。frame-latency-waitable により「Present内の不定な待ち」ではなく
		* 一定のゲートでCPUを待たせ、ペーシングを均し入力遅延を下げる。
		*/
		void WaitForFrameLatency();

		[[nodiscard]] TextureHandle GetCurrentBackBuffer() const
		{
			return IsDrawable() ? _backBuffers[_currentBackBufferIndex] : TextureHandle{};
		}
		[[nodiscard]] const SwapChainDesc& GetDesc() const { return _desc; }
		[[nodiscard]] IDXGISwapChain3* GetDxgiSwapChain() const { return _swapChain.Get(); }

		/**
		* 出力色空間を切り替える(バックバッファの形式も変わる = GetDesc().format)。バックバッファを作り直すので
		* GPU の完了を待つ(切り替えは稀な操作)。色空間をスワップチェーンが受け付けなければ元に戻して false。
		* 0 寸法(最小化)中は記録だけして次の Resize で適用する。
		*/
		bool SetColorSpace(SwapChainColorSpace colorSpace);
		[[nodiscard]] SwapChainColorSpace GetColorSpace() const noexcept { return _colorSpace; }
		/**
		* SDR(SwapChainColorSpace::Srgb)のときのバックバッファの形式を切り替える。B8G8R8A8_Unorm(既定)か R10G10B10A2_Unorm
		* (SDR の 10 bit 出力 = Docs/Design/HdrOutput.md §11。どちらも sRGB の形式ではない = 符号化はシェーダ)。それ以外の形式は false。
		* Srgb の間はバックバッファを作り直す(GPU の完了を待つ = 稀な操作)。HDR の間は記録だけして、Srgb へ戻るときに使う。
		*/
		bool SetSdrFormat(TextureFormat format);
		[[nodiscard]] TextureFormat GetSdrFormat() const noexcept { return _sdrFormat; }

		/**
		* 窓が載っているディスプレイの情報を更新する。毎フレーム呼んでよい(窓のモニタが変わったとき・アダプタ/出力の
		* 構成が変わったときだけ列挙し直し、OS の SDR 白レベルは 1 秒ごとに読み直す)。値が変わったら true。
		*/
		bool RefreshDisplayInfo();
		[[nodiscard]] const DisplayInfo& GetDisplayInfo() const noexcept { return _displayInfo; }

	private:
		void ReleaseBackBuffers();
		[[nodiscard]] bool ApplyColorSpace();

		DeviceD3D12& _device;
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
		SwapChainDesc _desc{};
		uint32_t _currentBackBufferIndex{ 0 };
		std::vector<TextureHandle> _backBuffers{};
		HANDLE _frameLatencyWaitable{ nullptr }; // FRAME_LATENCY_WAITABLE_OBJECT のイベント(所有)
		TextureFormat _sdrFormat{ TextureFormat::B8G8R8A8_Unorm }; // Srgb のときの形式(生成時の SwapChainDesc::format。SetSdrFormat で変わる)
		SwapChainColorSpace _colorSpace{ SwapChainColorSpace::Srgb };

		// ディスプレイ情報(RefreshDisplayInfo)。列挙用のファクトリはデバイスのものが古くなったら作り直す。
		DisplayInfo _displayInfo{};
		HMONITOR _displayMonitor{ nullptr };
		wchar_t _displayDeviceName[32]{}; // DXGI_OUTPUT_DESC1::DeviceName(SDR 白レベルの照会に使う)
		TRefCountPtr<IDXGIFactory6> _displayFactory{};
		PlatformInstant _lastSdrWhiteQuery{};
		bool _sdrWhiteQueried{ false };
	};
}
