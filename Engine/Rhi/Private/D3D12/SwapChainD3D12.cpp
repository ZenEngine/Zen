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

SwapChainD3D12::~SwapChainD3D12()
{
for (TextureD3D12* backBuffer : _backBuffers)
{
delete backBuffer;
}
_backBuffers.clear();
}

bool SwapChainD3D12::Init(DeviceD3D12& device, const SwapChainDesc& desc)
{
_device = &device;

IDXGIFactory6* factory{ _adapter.GetInstance().GetFactory() };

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
device.GetGraphicsQueueD3D12().GetNativeCommandQueue(),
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

hr = swapChain1->QueryInterface(IID_PPV_ARGS(_swapChain.GetInitAddress()));
if (FAILED(hr))
{
return false;
}

// Resize内で参照するため、ここで複製する。
_desc = desc;
Resize(desc.width, desc.height);

return true;
}

void SwapChainD3D12::Resize(uint32_t width, uint32_t height)
{
// 既存のバックバッファを解放する。
for (TextureD3D12* backBuffer : _backBuffers)
{
delete backBuffer;
}
_backBuffers.clear();

BOOL fullscreenState;
_swapChain->GetFullscreenState(&fullscreenState, nullptr);
_isFullScreen = fullscreenState;

// スワップチェーンのバッファをリサイズする。
const UINT swapChainFlags = _isTearingSupported ? DXGI_SWAP_CHAIN_FLAG_ALLOW_TEARING : 0u;
_swapChain->ResizeBuffers(
_desc.numBackBuffers,
width,
height,
DxgiUtils::ToSwapChainDxgiFormat(_desc.format),
swapChainFlags);

// 各バックバッファに対してRTVを作成する。
_backBuffers.resize(_desc.numBackBuffers);
CpuDescriptorHeapD3D12& rtvHeap = _device->GetRtvDescriptorHeap();
const DXGI_FORMAT rtvFormat = DxgiUtils::ToRenderTargetDxgiFormat(_desc.format);

for (uint32_t i = 0; i < _desc.numBackBuffers; ++i)
{
TRefCountPtr<ID3D12Resource> backBufferResource{};
HRESULT hr = _swapChain->GetBuffer(i, IID_PPV_ARGS(backBufferResource.GetInitAddress()));
if (FAILED(hr))
{
// バックバッファの取得に失敗した場合は既存のバッファをクリーンアップして終了する。
for (TextureD3D12* backBuffer : _backBuffers)
{
delete backBuffer;
}
_backBuffers.clear();
return;
}

const D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle = rtvHeap.AllocateHeapSlot();

const D3D12_RENDER_TARGET_VIEW_DESC rtvDesc
{
.Format = rtvFormat,
.ViewDimension = D3D12_RTV_DIMENSION_TEXTURE2D,
.Texture2D = { .MipSlice = 0, .PlaneSlice = 0 }
};
_device->GetDevice()->CreateRenderTargetView(backBufferResource.Get(), &rtvDesc, rtvHandle);

_backBuffers[i] = new TextureD3D12(*_device, backBufferResource.Get(), rtvHandle, D3D12_RESOURCE_STATE_PRESENT);
}

_desc.width = width;
_desc.height = height;
}

void SwapChainD3D12::Present(uint32_t syncInterval)
{
const UINT presentFlags{ !_isFullScreen && _isTearingSupported && syncInterval == 0 ? DXGI_PRESENT_ALLOW_TEARING : 0u };
_swapChain->Present(syncInterval, presentFlags);
}

ITexture* SwapChainD3D12::GetCurrentBackBuffer() const
{
return _backBuffers[_swapChain->GetCurrentBackBufferIndex()];
}
}
