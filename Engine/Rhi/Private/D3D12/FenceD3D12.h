#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>

struct ID3D12Fence;
namespace zen
{
	class FenceD3D12 final
	{
	public:

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
	};
}