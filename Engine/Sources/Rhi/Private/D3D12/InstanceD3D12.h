#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>

namespace zen::rhi
{
	class InstanceD3D12 final : public Instance
	{
	public:
		InstanceD3D12();
		~InstanceD3D12();
		InstanceD3D12(const InstanceD3D12&) = delete;
		InstanceD3D12& operator=(const InstanceD3D12&) = delete;

		IDXGIFactory6* GetDxgiFactory() const { return _dxgiFactory.Get(); }

		ResultCode Init(ValidationLevel validationLevel);
		ValidationLevel GetValidationLevel() const { return _validationLevel; }

		std::vector<TRefCountPtr<Adapter>> EnumerateAdaptersImpl();
		TRefCountPtr<Device> CreateDeviceImpl(Adapter* adapter);

	private:
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
		ValidationLevel _validationLevel{ ValidationLevel::Disabled };
	};

	template<>
	struct ResourceTraits<Instance>
	{
		using ConcreteType = InstanceD3D12;
	};
}