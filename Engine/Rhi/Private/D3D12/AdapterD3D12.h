#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>

namespace zen
{
	class InstanceD3D12;
	class DeviceD3D12;
	class AdapterD3D12 final
	{
	public:
		AdapterD3D12(InstanceD3D12& instance);

		AdapterD3D12(const AdapterD3D12&) = delete;
		AdapterD3D12& operator=(const AdapterD3D12&) = delete;

		IDXGIAdapter3* GetAdapter() const
		{
			return _dxgiAdapter.Get();
		}

		InstanceD3D12& GetInstance()
		{
			return _instance;
		}

		DeviceD3D12* GetDevice() const
		{
			return _device;
		}

	private:
		InstanceD3D12& _instance;
		TRefCountPtr<IDXGIAdapter3> _dxgiAdapter{};

		// @TODO: UniquePtrにするかUniqueResourceにするか。
		DeviceD3D12* _device;
	};
}