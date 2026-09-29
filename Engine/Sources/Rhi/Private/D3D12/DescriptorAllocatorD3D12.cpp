#include <ZnRhi/D3D12/DescriptorAllocatorD3D12.h>
#include <ZnCore/AssertionMacros.h>

namespace zen::rhi
{
	//----------------------------------------------------------------------
	// CpuDescriptorAllocatorD3D12
	//----------------------------------------------------------------------

	CpuDescriptorAllocatorD3D12::CpuDescriptorAllocatorD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t descriptorsPerHeap)
		: _heapType{ heapType }
		, _descriptorsPerHeap{ descriptorsPerHeap }
	{
	}

	void CpuDescriptorAllocatorD3D12::Init(ID3D12Device* device)
	{
		_device = device;
		_descriptorSizeInBytes = device->GetDescriptorHandleIncrementSize(_heapType);
	}

	CpuDescriptor CpuDescriptorAllocatorD3D12::Allocate()
	{
		if (_freeIds.empty())
		{
			AddHeap();
		}

		const uint32_t id{ _freeIds.back() };
		_freeIds.pop_back();

		const uint32_t heapIndex{ id / _descriptorsPerHeap };
		const uint32_t slotIndex{ id % _descriptorsPerHeap };
		const D3D12_CPU_DESCRIPTOR_HANDLE base{ _heaps[heapIndex]->GetCPUDescriptorHandleForHeapStart() };

		return CpuDescriptor
		{
			.handle = { base.ptr + static_cast<uint64_t>(slotIndex) * _descriptorSizeInBytes },
			.id = id
		};
	}

	void CpuDescriptorAllocatorD3D12::Free(CpuDescriptor descriptor)
	{
		if (!descriptor.IsValid())
		{
			return;
		}
		ZEN_ASSERT(descriptor.id < _heaps.size() * _descriptorsPerHeap);
		_freeIds.push_back(descriptor.id);
	}

	void CpuDescriptorAllocatorD3D12::AddHeap()
	{
		const D3D12_DESCRIPTOR_HEAP_DESC desc
		{
			.Type = _heapType,
			.NumDescriptors = _descriptorsPerHeap,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_NONE,
			.NodeMask = 0
		};

		TRefCountPtr<ID3D12DescriptorHeap> heap{};
		[[maybe_unused]] const HRESULT hr{ _device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(heap.GetInitAddress())) };
		ZEN_ASSERT(SUCCEEDED(hr));

		const uint32_t firstId{ static_cast<uint32_t>(_heaps.size()) * _descriptorsPerHeap };
		_heaps.emplace_back(std::move(heap));

		_freeIds.reserve(_freeIds.size() + _descriptorsPerHeap);
		for (uint32_t i{ 0 }; i < _descriptorsPerHeap; ++i)
		{
			// 末尾から積むことで、先頭スロットから順に割り当てられる。
			_freeIds.push_back(firstId + (_descriptorsPerHeap - 1 - i));
		}
	}

	//----------------------------------------------------------------------
	// BindlessHeapD3D12
	//----------------------------------------------------------------------

	BindlessHeapD3D12::BindlessHeapD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t capacity)
		: _heapType{ heapType }
		, _capacity{ capacity }
	{
	}

	bool BindlessHeapD3D12::Init(ID3D12Device* device)
	{
		const D3D12_DESCRIPTOR_HEAP_DESC desc
		{
			.Type = _heapType,
			.NumDescriptors = _capacity,
			.Flags = D3D12_DESCRIPTOR_HEAP_FLAG_SHADER_VISIBLE,
			.NodeMask = 0
		};

		if (FAILED(device->CreateDescriptorHeap(&desc, IID_PPV_ARGS(_heap.GetInitAddress()))))
		{
			return false;
		}

		_descriptorSizeInBytes = device->GetDescriptorHandleIncrementSize(_heapType);
		_cpuBase = _heap->GetCPUDescriptorHandleForHeapStart();
		return true;
	}

	uint32_t BindlessHeapD3D12::AllocateIndex()
	{
		if (!_freeIndices.empty())
		{
			const uint32_t index{ _freeIndices.back() };
			_freeIndices.pop_back();
			return index;
		}

		ZEN_ASSERT(_nextUnusedIndex < _capacity);
		return _nextUnusedIndex++;
	}

	void BindlessHeapD3D12::ReserveLeadingIndices(const uint32_t count)
	{
		ZEN_ASSERT(_nextUnusedIndex == 0 && _freeIndices.empty() && count <= _capacity);
		_nextUnusedIndex = count;
	}

	void BindlessHeapD3D12::FreeIndex(uint32_t index)
	{
		if (index == InvalidBindlessIndex)
		{
			return;
		}
		ZEN_ASSERT(index < _nextUnusedIndex);
		_freeIndices.push_back(index);
	}
}
