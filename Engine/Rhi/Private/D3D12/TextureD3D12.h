#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>

struct ID3D12Resource;

namespace zen
{
	class DeviceD3D12;

	class TextureD3D12 final
	{
	public:
		TextureD3D12(DeviceD3D12& device);

		TextureD3D12(const TextureD3D12&) = delete;
		TextureD3D12& operator=(const TextureD3D12&) = delete;

	private:
		TRefCountPtr<ID3D12Resource> _resource{};
	};
}