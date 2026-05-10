#include "InstanceD3D12.h"
#include "DeviceD3D12.h"
#include "AdapterD3D12.h"
#include <ZnCore/AssertionMacros.h>
#include <d3d12.h>
#include <dxgi1_6.h>
#include <dxgidebug.h>

extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = 619; }
// AgilitySDK.sharpmake.csのAgilitySDKProject.D3D12SDKPathと一致させること。
extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\"; }

namespace zen::rhi
{
	InstanceD3D12::InstanceD3D12()
	{
	}

	InstanceD3D12::~InstanceD3D12() = default;

	ResultCode InstanceD3D12::Init(ValidationLevel validationLevel)
	{
		_validationLevel = validationLevel;

#if ZEN_BUILD_DEBUG
		if (validationLevel != ValidationLevel::Disabled)
		{
			TRefCountPtr<ID3D12Debug> debugController{};
			if (SUCCEEDED(::D3D12GetDebugInterface(IID_PPV_ARGS(debugController.GetInitAddress()))))
			{
				debugController->EnableDebugLayer();
				if (validationLevel == ValidationLevel::Full)
				{
					TRefCountPtr<ID3D12Debug1> debugController1{};
					if (SUCCEEDED(debugController->QueryInterface(IID_PPV_ARGS(debugController1.GetInitAddress()))))
					{
						debugController1->SetEnableGPUBasedValidation(true);
					}
				}
			}
		}
#endif

		UINT dxgiFactoryFlags{ 0u };

#if ZEN_BUILD_DEBUG
		if (validationLevel != ValidationLevel::Disabled)
		{
			dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
		}
#endif

		HRESULT hr{ ::CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(_dxgiFactory.GetInitAddress())) };
		if (FAILED(hr))
		{
			return ResultCode::Failure;
		}

		return ResultCode::Success;
	}

	std::vector<TRefCountPtr<Adapter>> InstanceD3D12::EnumerateAdaptersImpl()
	{
		std::vector<TRefCountPtr<Adapter>> result{};
		DXGI_GPU_PREFERENCE dxgiGpuPreference{ DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE };

		// MSのサンプルが、DXGI_ERROR_NOT_FOUNDではなく、S_OKを見ている実装なのでそちらに合わせておく。
		TRefCountPtr<IDXGIAdapter1> dxgiAdapter{};
		for (UINT adapterIndex{ 0 }; SUCCEEDED(_dxgiFactory->EnumAdapterByGpuPreference(
			adapterIndex,
			dxgiGpuPreference,
			IID_PPV_ARGS(dxgiAdapter.GetInitAddress())));
			++adapterIndex)
		{
			DXGI_ADAPTER_DESC1 desc;
			dxgiAdapter->GetDesc1(&desc);

			if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}

			// https://www.zotac.com/jp/product/graphics_card/zotac-gaming-geforce-gtx-1650-gddr6?utm_source=chatgpt.com#spec
			if (FAILED(D3D12CreateDevice(dxgiAdapter.Get(), D3D_FEATURE_LEVEL_12_1, __uuidof(ID3D12Device), nullptr)))
			{
				continue;
			}

			TRefCountPtr<AdapterD3D12> adapter{ new AdapterD3D12(*this), false };
			result.emplace_back(adapter);	
		}

		return result;
	}

	TRefCountPtr<Device> InstanceD3D12::CreateDeviceImpl(Adapter* adapter)
	{
		DeviceD3D12* instance{ new DeviceD3D12(*ResourceCast(adapter)) };
		if (instance->Init() == ResultCode::Success)
		{
			return TRefCountPtr<Device>(instance, false);
		}
		instance->Release();
		return nullptr;
	}

	std::unique_ptr<Instance> CreateInstance(ValidationLevel validationLevel)
	{
		std::unique_ptr<InstanceD3D12> instance{ std::make_unique<InstanceD3D12>() };
		if (instance->Init(validationLevel) == ResultCode::Success)
		{
			return std::move(instance);
		}
		return nullptr;
	}
}