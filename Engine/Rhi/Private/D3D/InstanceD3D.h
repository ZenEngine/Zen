#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>

namespace zen
{
	class InstanceD3D final : public IInstance
	{
	public:
		InstanceD3D();
		InstanceD3D(const InstanceD3D&) = delete;
		InstanceD3D& operator=(const InstanceD3D&) = delete;

		IDXGIFactory4* GetFactory() const { return _dxgiFactory.Get(); }

		bool Init();

	private:
		static InstanceD3D* _instance;
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
	};
}