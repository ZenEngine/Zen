#pragma once
#include <ZnRhi/Rhi.h>

namespace zen
{
	class BufferD3D12 final
	{
	public:
		bool Init(const BufferDesc& desc);
	};
}