#include "InstanceD3D.h"
#include <ZnMinimalCore/AssertionMacros.h>
namespace zen
{
	InstanceD3D::InstanceD3D()
	{
		ZEN_ASSERT(!_instance, "InstanceD3D already exists");
		_instance = this;
	}

	bool InstanceD3D::Init()
	{
		UINT dxgiFactoryFlags{ 0 };


		HRESULT hr{ ::CreateDXGIFactory2(dxgiFactoryFlags, IID_PPV_ARGS(_dxgiFactory.GetInitAddress())) };
		if (FAILED(hr))
		{
			return false;
		}

		return true;
	}
}