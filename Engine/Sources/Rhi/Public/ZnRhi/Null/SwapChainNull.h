#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>
#include <vector>

namespace zen::rhi
{
	class DeviceNull;

	/**
	* Null RHI のスワップチェーン。Present 等は no-op。
	* バックバッファは Device のテクスチャプールにダミー登録され、有効な TextureHandle を返す。
	*/
	class ZNRHI_API SwapChainNull final
	{
	public:
		SwapChainNull(DeviceNull& device, const SwapChainDesc& desc);
		~SwapChainNull() = default;

		SwapChainNull(const SwapChainNull&) = delete;
		SwapChainNull& operator=(const SwapChainNull&) = delete;

		ResultCode Init();

		bool Resize(uint32_t width, uint32_t height);
		void Present(uint32_t /*syncInterval*/) { Advance(); }
		void WaitForFrameLatency() {}

		[[nodiscard]] TextureHandle GetCurrentBackBuffer() const { return IsDrawable() ? _backBuffers[_currentBackBufferIndex] : TextureHandle{}; }
		/** D3D12 版と同じ契約(0 寸法は描画不可)。Null はバックバッファの有無で判定する。 */
		[[nodiscard]] bool IsDrawable() const noexcept { return !_backBuffers.empty(); }
		[[nodiscard]] const SwapChainDesc& GetDesc() const { return _desc; }

		/** D3D12 版と同じ契約(形式を色空間に合わせてバックバッファを作り直す)。Null は常に受け付ける。 */
		bool SetColorSpace(SwapChainColorSpace colorSpace);
		[[nodiscard]] SwapChainColorSpace GetColorSpace() const noexcept { return _colorSpace; }
		/**
		* SDR(SwapChainColorSpace::Srgb)のときのバックバッファの形式を切り替える。B8G8R8A8_Unorm(既定)か R10G10B10A2_Unorm
		* (SDR の 10 bit 出力 = Docs/Design/HdrOutput.md §11。どちらも sRGB の形式ではない = 符号化はシェーダ)。それ以外の形式は false。
		* Srgb の間はバックバッファを作り直す(GPU の完了を待つ = 稀な操作)。HDR の間は記録だけして、Srgb へ戻るときに使う。
		*/
		bool SetSdrFormat(TextureFormat format);
		[[nodiscard]] TextureFormat GetSdrFormat() const noexcept { return _sdrFormat; }
		/** Null にディスプレイは無い(DisplayInfo は常に invalid)。 */
		bool RefreshDisplayInfo() noexcept { return false; }
		[[nodiscard]] const DisplayInfo& GetDisplayInfo() const noexcept { return _displayInfo; }

	private:
		void CreateBackBuffers();
		void Advance() { _currentBackBufferIndex = (_currentBackBufferIndex + 1) % static_cast<uint32_t>(_backBuffers.size()); }

		DeviceNull& _device;
		SwapChainDesc _desc{};
		uint32_t _currentBackBufferIndex{ 0 };
		std::vector<TextureHandle> _backBuffers{};
		TextureFormat _sdrFormat{ TextureFormat::B8G8R8A8_Unorm };
		SwapChainColorSpace _colorSpace{ SwapChainColorSpace::Srgb };
		DisplayInfo _displayInfo{};
	};
}
