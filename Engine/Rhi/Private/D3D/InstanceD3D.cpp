#include "InstanceD3D.h"

namespace zen
{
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