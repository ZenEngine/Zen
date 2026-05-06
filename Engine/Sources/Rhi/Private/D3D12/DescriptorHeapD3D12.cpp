#include "DescriptorHeapD3D12.h"
#include "DeviceD3D12.h"
#include <ZnCore/AssertionMacros.h>

namespace zen::rhi
{
	CpuDescriptorHeapD3D12::CpuDescriptorHeapD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t numDescriptors, uint32_t nodeMask)
		: _device{ nullptr }
		, _desc {
			.Type = heapType,
			.NumDescriptors = numDescriptors,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
			.NodeMask = nodeMask
		}
	{
	}

	bool CpuDescriptorHeapD3D12::Init(ID3D12Device* device)
	{
		_device = device;
		_descriptorSizeInBytes = device->GetDescriptorHandleIncrementSize(_desc.Type);
		return true;
	}

	D3D12_CPU_DESCRIPTOR_HANDLE CpuDescriptorHeapD3D12::AllocateHeapSlot(HeapIndex* outIndex)
	{
		std::lock_guard lock{ _mutex };

		if (_freeHeapIndices.empty())
		{
			AllocateHeap();
		}

		const HeapIndex index{ _freeHeapIndices.front() };
		HeapEntry& heapEntry = _heapEntries[index];

		FreeRange& range{ heapEntry.freeList.front() };
		D3D12_CPU_DESCRIPTOR_HANDLE ret{ range.start };
		range.start += _descriptorSizeInBytes;

		if (range.start == range.end)
		{
			heapEntry.freeList.pop_front();
			if (heapEntry.freeList.empty()) 
			{
				_freeHeapIndices.pop_front();
			}
		}

		if (outIndex)
		{
			*outIndex = index;
		}

		return ret;
	}

	void CpuDescriptorHeapD3D12::FreeHeapSlot(D3D12_CPU_DESCRIPTOR_HANDLE offset, HeapIndex heapIndex)
	{
		std::lock_guard lock{ _mutex };

		HeapEntry& heapEntry{ _heapEntries[heapIndex] };
		FreeRange newRange{ offset.ptr, offset.ptr + _descriptorSizeInBytes };

		bool found{ false };

		for (auto it = heapEntry.freeList.begin(), end = heapEntry.freeList.end();
			it != end && !found;
			++it)
		{
			FreeRange& range = *it;
			ZEN_ASSERT(range.start <= range.end);
			if (range.start == offset.ptr + _descriptorSizeInBytes)
			{
				range.start = offset.ptr;
				found = true;
			}
			else if (range.end == offset.ptr)
			{
				range.end += _descriptorSizeInBytes;
				found = true;
			}
			else
			{
				ZEN_ASSERT(range.end < offset.ptr || range.start > offset.ptr);
				if (range.start > offset.ptr)
				{
					heapEntry.freeList.insert(it, newRange);
					found = true;
				}
			}
		}

		if (!found)
		{
			if (heapEntry.freeList.empty())
			{
				_freeHeapIndices.push_back(heapIndex);
			}
			heapEntry.freeList.push_back(newRange);
		}
	}

	void CpuDescriptorHeapD3D12::AllocateHeap()
	{
		HeapEntry newEntry;
		_device->CreateDescriptorHeap(
			&_desc,
			IID_PPV_ARGS(newEntry.descriptorHeap.GetInitAddress()));

		D3D12_CPU_DESCRIPTOR_HANDLE heapBase{ newEntry.descriptorHeap->GetCPUDescriptorHandleForHeapStart() };
		newEntry.freeList.push_back({ heapBase.ptr, heapBase.ptr + _desc.NumDescriptors * _descriptorSizeInBytes });


		_heapEntries.emplace_back(std::move(newEntry));
		_freeHeapIndices.push_back(static_cast<HeapIndex>(_heapEntries.size() - 1));
	}
}

