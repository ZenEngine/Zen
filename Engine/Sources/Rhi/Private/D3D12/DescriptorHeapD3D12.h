#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <mutex>
#include <list>
#include <deque>

namespace zen::rhi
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
		using HeapIndex = uint32_t;
		using HeapOffsetRaw = decltype(D3D12_CPU_DESCRIPTOR_HANDLE::ptr);

		CpuDescriptorHeapD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t numDescriptors, uint32_t nodeMask);

		CpuDescriptorHeapD3D12(const CpuDescriptorHeapD3D12&) = delete;
		CpuDescriptorHeapD3D12& operator=(const CpuDescriptorHeapD3D12&) = delete;

		bool Init(ID3D12Device* device);

		D3D12_CPU_DESCRIPTOR_HANDLE AllocateHeapSlot(HeapIndex* outIndex = nullptr);

		void FreeHeapSlot(D3D12_CPU_DESCRIPTOR_HANDLE offset, HeapIndex heapIndex);

	private:
		struct FreeRange
		{
			HeapOffsetRaw start;
			HeapOffsetRaw end;
		};

		struct HeapEntry
		{
			TRefCountPtr<ID3D12DescriptorHeap> descriptorHeap{};
			std::list<FreeRange> freeList{};
		};

		void AllocateHeap();

		ID3D12Device* _device;
		D3D12_DESCRIPTOR_HEAP_DESC _desc;
		uint32_t _descriptorSizeInBytes{};
		std::mutex _mutex{};

		std::deque<HeapEntry> _heapEntries{};
		std::list<HeapIndex> _freeHeapIndices{};
	};
}