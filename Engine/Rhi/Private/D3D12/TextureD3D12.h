#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <ZnRhi/Rhi.h>
#include <d3d12.h>

struct ID3D12Resource;

namespace zen
{
	class DeviceD3D12;

	class TextureD3D12 final : public ITexture
	{
	public:
		TextureD3D12(DeviceD3D12& device, ID3D12Resource* resource, D3D12_CPU_DESCRIPTOR_HANDLE rtvHandle, D3D12_RESOURCE_STATES initialState = D3D12_RESOURCE_STATE_PRESENT);

		TextureD3D12(const TextureD3D12&) = delete;
		TextureD3D12& operator=(const TextureD3D12&) = delete;

		// ~IRefCounted
		void AddRef() override {}
		void Release() override {}
		// ~IRefCounted

		// ~IDeviceChild
		IDevice* GetDevice() const override;
		// ~IDeviceChild

		[[nodiscard]] ID3D12Resource* GetResource() const noexcept { return _resource.Get(); }
		[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetRTVHandle() const noexcept { return _rtvHandle; }
		[[nodiscard]] D3D12_RESOURCE_STATES GetCurrentState() const noexcept { return _currentState; }
		void SetCurrentState(D3D12_RESOURCE_STATES state) noexcept { _currentState = state; }

	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12Resource> _resource{};
		D3D12_CPU_DESCRIPTOR_HANDLE _rtvHandle{};
		D3D12_RESOURCE_STATES _currentState{};
	};
}