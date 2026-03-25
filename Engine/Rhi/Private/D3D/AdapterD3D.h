#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <dxgi1_4.h>

namespace zen
{
	class AdapterD3D final
	{
	public:
		AdapterD3D(const AdapterD3D&) = delete;
		AdapterD3D& operator=(const AdapterD3D&) = delete;

		IDXGIAdapter3* GetAdapter() const 
		{
			return _dxgiAdapter.Get(); 
		}

	private:
		TRefCountPtr<IDXGIAdapter3> _dxgiAdapter{};
	};
}