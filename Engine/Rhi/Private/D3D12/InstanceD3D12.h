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

		IDXGIFactory6* GetFactory() const { return _dxgiFactory.Get(); }

		bool Init();

	private:
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
	};
}