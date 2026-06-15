#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Memory/RefCountPtr.h>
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

		bool Resize(uint32_t width, uint32_t height);
		void Present(uint32_t syncInterval);

		/**
		* フレーム生成の先頭で呼ぶ。frame-latency-waitable により「Present内の不定な待ち」ではなく
		* 一定のゲートでCPUを待たせ、ペーシングを均し入力遅延を下げる。
		*/
		void WaitForFrameLatency();

		[[nodiscard]] TextureHandle GetCurrentBackBuffer() const { return _backBuffers[_currentBackBufferIndex]; }
		[[nodiscard]] const SwapChainDesc& GetDesc() const { return _desc; }
		[[nodiscard]] IDXGISwapChain3* GetDxgiSwapChain() const { return _swapChain.Get(); }

	private:
		void ReleaseBackBuffers();

		DeviceD3D12& _device;
		TRefCountPtr<IDXGISwapChain3> _swapChain{};
		SwapChainDesc _desc{};
		uint32_t _currentBackBufferIndex{ 0 };
		std::vector<TextureHandle> _backBuffers{};
		HANDLE _frameLatencyWaitable{ nullptr }; // FRAME_LATENCY_WAITABLE_OBJECT のイベント(所有)
	};
}
