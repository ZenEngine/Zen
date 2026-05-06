#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>
#include <vector>

namespace zen::rhi
{
	class InstanceD3D12 final : public Instance
	{
	public:
		InstanceD3D12();
		InstanceD3D12(const InstanceD3D12&) = delete;
		InstanceD3D12& operator=(const InstanceD3D12&) = delete;

		IDXGIFactory6* GetFactory() const { return _dxgiFactory.Get(); }

		bool Init(ValidationLevel validationLevel);

		// ~Instance
		bool EnumerateAdapters(AdapterPreference preference, std::vector<std::unique_ptr<Adapter>>& outAdapters) override;
		bool CreateDevice(Adapter* adapter, Device** outDevice) override;
		// ~Instance

	private:
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
	};
}