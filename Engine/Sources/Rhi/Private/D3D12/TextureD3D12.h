#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnRhi/Rhi.h>

struct ID3D12Resource;

namespace zen
{
	class DeviceD3D12;

	class TextureD3D12 final : public Texture
	{
	public:
		TextureD3D12(DeviceD3D12& device);

		TextureD3D12(const TextureD3D12&) = delete;
		TextureD3D12& operator=(const TextureD3D12&) = delete;

		// ~IRefCounted
		void AddRef() override 
		{
			DeviceResource::AddRef();
		}
		void Release() override 
		{
			DeviceResource::Release();
		}
		// ~IRefCounted

		const TextureDesc& GetDesc() const { return _desc; }

		bool CreateRenderTargetView(const TextureViewDesc& desc);

	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12Resource> _resource{};
		TextureDesc _desc{};
	};

	template<>
	struct ResourceTraits<Texture>
	{
		using ConcreteType = TextureD3D12;
	};
}