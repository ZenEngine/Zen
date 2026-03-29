#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <mutex>
#include <cstdint>

namespace zen
{
	class DeviceD3D12;

	/**
	* Non-ShaderVisibleのDescriptorHeap
	* Non-ShaderVisibleの場合、ディスクリプタは連続している必要がない。
	* RTVやDSVのようなシンプルで寿命が長いもの用。
	*/
	class CpuDescriptorHeapD3D12 final
	{
	public:
		CpuDescriptorHeapD3D12(DeviceD3D12& device, uint32_t numDescriptors, D3D12_DESCRIPTOR_HEAP_TYPE heapType);

		CpuDescriptorHeapD3D12(const CpuDescriptorHeapD3D12&) = delete;
		CpuDescriptorHeapD3D12& operator=(const CpuDescriptorHeapD3D12&) = delete;

		D3D12_CPU_DESCRIPTOR_HANDLE AllocateHeapSlot();

	private:
		TRefCountPtr<ID3D12DescriptorHeap> _descriptorHeap{};
		uint32_t _descriptorSizeInBytes{};
		D3D12_CPU_DESCRIPTOR_HANDLE _cpuStart{};
		uint32_t _allocatedCount{ 0 };
		std::mutex _mutex{};
	};
}