#include "DescriptorHeapD3D12.h"
#include "DeviceD3D12.h"

namespace zen
{
	CpuDescriptorHeapD3D12::CpuDescriptorHeapD3D12(ID3D12Device* device, D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t numDescriptors, uint32_t nodeMask)
		: _device{ device }
		, _desc {
			.Type = heapType,
			.NumDescriptors = numDescriptors,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
			.NodeMask = nodeMask
		}
		, _descriptorSizeInBytes{ device->GetDescriptorHandleIncrementSize(heapType) }
	{
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptorHeapD3D12::AllocateHeapSlot()
	{
		std::lock_guard lock{ _mutex };

		return D3D12_CPU_DESCRIPTOR_HANDLE();
	}

	void CpuDescriptorHeapD3D12::FreeHeapSlot(D3D12_CPU_DESCRIPTOR_HANDLE offset, HeapIndex heapIndex)
	{
		std::lock_guard lock{ _mutex };
	}

	void CpuDescriptorHeapD3D12::AllocateHeap()
	{
		HeapEntry newEntry;
		_device->CreateDescriptorHeap(
			&_desc,
			IID_PPV_ARGS(newEntry.descriptorHeap.GetInitAddress()));
	}
}

