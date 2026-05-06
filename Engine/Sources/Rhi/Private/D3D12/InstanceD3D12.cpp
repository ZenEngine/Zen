#include "InstanceD3D12.h"
#include "AdapterD3D12.h"
#include <ZnCore/AssertionMacros.h>
#include <d3d12.h>
#include <dxgi1_6.h>

extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = 619; }
// AgilitySDK.sharpmake.csのAgilitySDKProject.D3D12SDKPathと一致させること。
extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\"; }

namespace zen::rhi
{
	InstanceD3D12::InstanceD3D12()
	{
	}

	bool InstanceD3D12::Init(ValidationLevel validationLevel)
	{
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

		const HRESULT hr{ ::CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(_dxgiFactory.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}

		return true;
	}

	bool InstanceD3D12::EnumerateAdapters(AdapterPreference preference, std::vector<std::unique_ptr<Adapter>>& outAdapters)
	{
		outAdapters.clear();

		// AdapterPreference を DXGI_GPU_PREFERENCE にマッピングします。
		DXGI_GPU_PREFERENCE dxgiGpuPreference{};
		switch (preference)
		{
		case AdapterPreference::HighPerformance:
			dxgiGpuPreference = DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE;
			break;
		case AdapterPreference::MinimumPower:
			dxgiGpuPreference = DXGI_GPU_PREFERENCE_MINIMUM_POWER;
			break;
		case AdapterPreference::Unspecified:
		default:
			dxgiGpuPreference = DXGI_GPU_PREFERENCE_UNSPECIFIED;
			break;
		}

		TRefCountPtr<IDXGIAdapter1> dxgiAdapter{};
		for (UINT adapterIndex{ 0 }; SUCCEEDED(_dxgiFactory->EnumAdapterByGpuPreference(
			adapterIndex,
			dxgiGpuPreference,
			IID_PPV_ARGS(dxgiAdapter.GetInitAddress())));
			++adapterIndex)
		{
			DXGI_ADAPTER_DESC1 desc{};
			dxgiAdapter->GetDesc1(&desc);

			// ソフトウェアアダプタ（WARPなど）はスキップします。
			if (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE)
			{
				continue;
			}

			// D3D_FEATURE_LEVEL_12_1 以上をサポートするアダプタのみを列挙します。
			// GTX1650合わせでD3D_FEATURE_LEVEL_12_1。ppDeviceにnullptrを渡してサポート確認のみ行います。
			if (FAILED(D3D12CreateDevice(dxgiAdapter.Get(), D3D_FEATURE_LEVEL_12_1, __uuidof(ID3D12Device), nullptr)))
			{
				continue;
			}

			auto adapter{ std::make_unique<AdapterD3D12>(*this) };
			if (!adapter->Init(dxgiAdapter.Get()))
			{
				continue;
			}

			outAdapters.push_back(std::move(adapter));
		}

		return !outAdapters.empty();
	}

	bool InstanceD3D12::CreateDevice(Adapter* adapter, Device** outDevice)
	{
		if (!adapter || !outDevice)
		{
			return false;
		}

		AdapterD3D12* const adapterD3D12{ static_cast<AdapterD3D12*>(adapter) };
		return adapterD3D12->CreateDevice(outDevice);
	}

	Instance* CreateInstance(ValidationLevel validationLevel)
	{
		InstanceD3D12* instance{ new InstanceD3D12() };
		instance->Init(validationLevel);
		return instance;
	}
}