#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>

namespace zen
{
	class InstanceD3D12 final : public IInstance
	{
	public:
		InstanceD3D12();
		InstanceD3D12(const InstanceD3D12&) = delete;
		InstanceD3D12& operator=(const InstanceD3D12&) = delete;

		bool Init();

		// ~IInstance
		IDevice* CreateDevice() override;
		// ~IInstance

		[[nodiscard]] IDXGIFactory6* GetFactory() const { return _dxgiFactory.Get(); }
		[[nodiscard]] IDXGIAdapter3* GetAdapter() const { return _adapter.Get(); }

	private:
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
		TRefCountPtr<IDXGIAdapter3> _adapter{};
	};
}