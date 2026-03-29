#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>
#include <vector>

namespace zen
{
class AdapterD3D12;
class DeviceD3D12;
class TextureD3D12;

class SwapChainD3D12 final : public ISwapChain
{
public:
explicit SwapChainD3D12(AdapterD3D12& adapter);

SwapChainD3D12(const SwapChainD3D12&) = delete;
SwapChainD3D12& operator=(const SwapChainD3D12&) = delete;

~SwapChainD3D12();

bool Init(DeviceD3D12& device, const SwapChainDesc& desc);
void Resize(uint32_t width, uint32_t height);

// ~ISwapChain
void Present(uint32_t syncInterval) override;
ITexture* GetCurrentBackBuffer() const override;
// ~ISwapChain

[[nodiscard]] IDXGISwapChain3* GetSwapChain() const { return _swapChain.Get(); }

private:
AdapterD3D12& _adapter;
DeviceD3D12* _device{ nullptr };
TRefCountPtr<IDXGISwapChain3> _swapChain{};
bool _isTearingSupported{ false };
bool _isFullScreen{ false };
SwapChainDesc _desc{};
std::vector<TextureD3D12*> _backBuffers{};
};
}
