#include "AdapterD3D12.h"
#include "DeviceD3D12.h"
#include "InstanceD3D12.h"
#include <Windows.h>
#include <cstring>

namespace zen::rhi
{
	AdapterD3D12::AdapterD3D12(InstanceD3D12& instance)
		: _instance{ instance }
	{
	}

	bool AdapterD3D12::Init(IDXGIAdapter1* dxgiAdapter)
	{
		if (!dxgiAdapter)
		{
			return false;
		}

		if (FAILED(dxgiAdapter->QueryInterface(IID_PPV_ARGS(_dxgiAdapter.GetInitAddress()))))
		{
			return false;
		}

		DXGI_ADAPTER_DESC1 desc{};
		if (FAILED(_dxgiAdapter->GetDesc1(&desc)))
		{
			return false;
		}

		// DXGI_ADAPTER_DESC1のDescriptionはワイド文字列なのでUTF-8に変換する。
		const int32_t convertedLen{ ::WideCharToMultiByte(
			CP_UTF8, 0,
			desc.Description, -1,
			_info.name, static_cast<int32_t>(sizeof(_info.name)) - 1,
			nullptr, nullptr) };
		if (convertedLen == 0)
		{
			_info.name[0] = '\0';
		}
		else
		{
			// 末尾のnull終端を保証します。
			_info.name[sizeof(_info.name) - 1] = '\0';
		}

		_info.dedicatedVideoMemory = static_cast<uint64_t>(desc.DedicatedVideoMemory);
		_info.isSoftware = (desc.Flags & DXGI_ADAPTER_FLAG_SOFTWARE) != 0;

		return true;
	}

	bool AdapterD3D12::CreateDevice(Device** outDevice)
	{
		if (!outDevice)
		{
			return false;
		}

		auto device{ std::make_unique<DeviceD3D12>(*this) };
		if (!device->Init())
		{
			return false;
		}

		*outDevice = device.get();
		_device = std::move(device);

		return true;
	}
}