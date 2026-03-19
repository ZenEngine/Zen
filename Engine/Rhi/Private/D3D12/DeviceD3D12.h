#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>

struct ID3D12Device;

namespace zen
{
	class DeviceD3D12
	{
	public:
		ID3D12Device* GetDevice() const noexcept { return _device.Get(); }

	private:
		TRefCountPtr<ID3D12Device> _device{};
	};
}