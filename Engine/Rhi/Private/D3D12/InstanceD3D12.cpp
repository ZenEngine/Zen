#include "InstanceD3D12.h"
#include "AdapterD3D12.h"
#include "DeviceD3D12.h"
#include <ZnMinimalCore/AssertionMacros.h>
#include <d3d12.h>
#include <dxgi1_6.h>

namespace zen
{
namespace
{
TRefCountPtr<IDXGIAdapter3> FindHardwareAdapter(IDXGIFactory6& dxgiFactory, D3D_FEATURE_LEVEL minimumFeatureLevel)
{
constexpr DXGI_GPU_PREFERENCE gpuPreference{ DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE };

// MSのサンプルが、DXGI_ERROR_NOT_FOUNDではなく、S_OKを見ている実装なのでそちらに合わせておく。
TRefCountPtr<IDXGIAdapter1> dxgiAdapter1{};
for (UINT adapterIndex{ 0 }; SUCCEEDED(dxgiFactory.EnumAdapterByGpuPreference(
adapterIndex,
gpuPreference,
IID_PPV_ARGS(dxgiAdapter1.GetInitAddress())));
++adapterIndex)
{
DXGI_ADAPTER_DESC1 desc;
dxgiAdapter1->GetDesc1(&desc);

if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
{
continue;
}

// ここでは実際にデバイスを作成するのではなく、D3D_FEATURE_LEVELをサポートするかどうかを確認するために、ppDeviceにnullptrを指定しています。
if (SUCCEEDED(D3D12CreateDevice(dxgiAdapter1.Get(), minimumFeatureLevel, __uuidof(ID3D12Device), nullptr)))
{
TRefCountPtr<IDXGIAdapter3> dxgiAdapter3{};
if (SUCCEEDED(dxgiAdapter1->QueryInterface(IID_PPV_ARGS(dxgiAdapter3.GetInitAddress()))))
{
return dxgiAdapter3;
}
}
}

return nullptr;
}
}

InstanceD3D12::InstanceD3D12()
{
}

bool InstanceD3D12::Init()
{
UINT dxgiFactoryFlags{ 0u };

#if ZEN_BUILD_DEBUG
RhiValidationLevel validationLevel{ RhiValidationLevel::Full };

if (validationLevel != RhiValidationLevel::Disabled)
{
TRefCountPtr<ID3D12Debug> debugController{};
if (SUCCEEDED(::D3D12GetDebugInterface(IID_PPV_ARGS(debugController.GetInitAddress()))))
{
debugController->EnableDebugLayer();
if (validationLevel == RhiValidationLevel::Full)
{
TRefCountPtr<ID3D12Debug1> debugController1{};
if (SUCCEEDED(debugController->QueryInterface(IID_PPV_ARGS(debugController1.GetInitAddress()))))
{
debugController1->SetEnableGPUBasedValidation(true);
}
}
}
dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
}
#endif

HRESULT hr{ ::CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(_dxgiFactory.GetInitAddress())) };
if (FAILED(hr))
{
return false;
}

// GTX1650合わせでD3D_FEATURE_LEVEL_12_1
_adapter = FindHardwareAdapter(*_dxgiFactory.Get(), D3D_FEATURE_LEVEL_12_1);
if (!_adapter.IsValid())
{
return false;
}

return true;
}

IDevice* InstanceD3D12::CreateDevice()
{
// InstanceD3D12 が AdapterD3D12 のオーナーとなる。
// AdapterD3D12 は InstanceD3D12 への参照を持つため、InstanceD3D12 の寿命が先に尽きないよう注意。
auto* adapter = new AdapterD3D12(*this);
auto* device = new DeviceD3D12(*adapter);
if (!device->Init())
{
delete device;
delete adapter;
return nullptr;
}
return device;
}

IInstance* CreateInstance(const InstanceDesc& desc)
{
auto* instance = new InstanceD3D12();
instance->Init();
return instance;
}
}
