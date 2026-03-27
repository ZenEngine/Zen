#include "DescriptorHeapD3D12.h"
#include "DeviceD3D12.h"

namespace zen
{
	CpuDescriptorHeapD3D12::CpuDescriptorHeapD3D12(DeviceD3D12& device, uint32_t numDescriptors, D3D12_DESCRIPTOR_HEAP_TYPE heapType)
	{
		// NonShaderVisibleのヒープは連続している必要がないため、プールアロケーターを使用して管理する。
		ID3D12Device* d3d12Device = device.GetDevice();

		const D3D12_DESCRIPTOR_HEAP_DESC desc
		{
			.Type = heapType,
			.NumDescriptors = numDescriptors,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
			.NodeMask = 0
		};

		d3d12Device->CreateDescriptorHeap(
			&desc,
			IID_PPV_ARGS(_descriptorHeap.GetInitAddress()));

		_descriptorSizeInBytes = d3d12Device->GetDescriptorHandleIncrementSize(desc.Type);
		_cpuStart = _descriptorHeap->GetCPUDescriptorHandleForHeapStart();
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptorHeapD3D12::AllocateHeapSlot()
	{
		std::lock_guard lock{ _mutex };

		return D3D12_CPU_DESCRIPTOR_HANDLE();
	}
}

