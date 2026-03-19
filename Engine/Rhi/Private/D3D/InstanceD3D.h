#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_6.h>

namespace zen
{
	class InstanceD3D final
	{
	public:
		InstanceD3D(const InstanceD3D&) = delete;
		InstanceD3D& operator=(const InstanceD3D&) = delete;

		IDXGIFactory4* GetFactory() const { return _dxgiFactory.Get(); }

		bool Init();

	private:
		TRefCountPtr<IDXGIFactory6> _dxgiFactory{};
	};
}