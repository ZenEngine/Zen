#include "InstanceD3D12.h"
#include <ZnCore/AssertionMacros.h>
#include <d3d12.h>
#include <dxgi1_6.h>

extern "C" { __declspec(dllexport) extern const UINT D3D12SDKVersion = 619; }
// AgilitySDK.sharpmake.csのAgilitySDKProject.D3D12SDKPathと一致させること。
extern "C" { __declspec(dllexport) extern const char* D3D12SDKPath = ".\\D3D12\\"; }

namespace zen::rhi
{
	namespace 
	{
		TRefCountPtr<IDXGIAdapter1> FindHardwareAdapter(IDXGIFactory6& dxgiFactory, D3D_FEATURE_LEVEL minimumFeatureLevel)
		{
			constexpr DXGI_GPU_PREFERENCE gpuPreference{ DXGI_GPU_PREFERENCE_HIGH_PERFORMANCE };

			// MSのサンプルが、DXGI_ERROR_NOT_FOUNDではなく、S_OKを見ている実装なのでそちらに合わせておく。
			TRefCountPtr<IDXGIAdapter1> dxgiAdapter{};
			for (UINT adapterIndex{ 0 }; SUCCEEDED(dxgiFactory.EnumAdapterByGpuPreference(
				adapterIndex,
				gpuPreference,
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
				if (SUCCEEDED(D3D12CreateDevice(dxgiAdapter.Get(), minimumFeatureLevel, __uuidof(ID3D12Device), nullptr)))
				{
					return dxgiAdapter;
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
		}
#endif

		UINT dxgiFactoryFlags{ 0u };

#if ZEN_BUILD_DEBUG
		if (validationLevel != RhiValidationLevel::Disabled)
		{
			dxgiFactoryFlags |= DXGI_CREATE_FACTORY_DEBUG;
		}
#endif

		HRESULT hr{ ::CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(_dxgiFactory.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}

		// ここでは実際にデバイスを作成するのではなく、D3D_FEATURE_LEVELをサポートするかどうかを確認するために、ppDeviceにnullptrを指定しています。
		// GTX1650合わせでD3D_FEATURE_LEVEL_12_1
		TRefCountPtr<IDXGIAdapter1> dxgiAdapter{ FindHardwareAdapter(*_dxgiFactory.Get(), D3D_FEATURE_LEVEL_12_1)};

		return true;
	}

	Instance* CreateInstance(const InstanceDesc& desc)
	{
		InstanceD3D12* instance{ new InstanceD3D12() };
		instance->Init();
		return instance;
	}
}