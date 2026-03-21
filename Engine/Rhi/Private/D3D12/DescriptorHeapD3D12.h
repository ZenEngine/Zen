#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>

struct ID3D12DescriptorHeap;
namespace zen
{
	class DescriptorHeapD3D12
	{
	public:
		DescriptorHeapD3D12();

	private:
		TRefCountPtr<ID3D12DescriptorHeap> _descriptorHeap{};
	};
}