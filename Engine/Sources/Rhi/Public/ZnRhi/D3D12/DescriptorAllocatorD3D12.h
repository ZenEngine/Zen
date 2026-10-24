#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <cstdint>
#include <vector>

namespace zen::rhi
{
	/** CPUディスクリプタ(RTV/DSV)1個分。idは解放時にアロケータへ返すための内部値。 */
	struct CpuDescriptor final
	{
		D3D12_CPU_DESCRIPTOR_HANDLE handle{ 0 };
		uint32_t id{ 0xFFFFFFFFu };

		[[nodiscard]] bool IsValid() const noexcept { return id != 0xFFFFFFFFu; }
	};

	/**
	* Non-ShaderVisibleなディスクリプタのアロケータ(RTV/DSV用)。
	* 固定サイズのヒープを必要に応じて追加し、フリーリストで1個ずつ割り当てる。
	*/
	class CpuDescriptorAllocatorD3D12 final
	{
	public:
		CpuDescriptorAllocatorD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t descriptorsPerHeap);

		CpuDescriptorAllocatorD3D12(const CpuDescriptorAllocatorD3D12&) = delete;
		CpuDescriptorAllocatorD3D12& operator=(const CpuDescriptorAllocatorD3D12&) = delete;

		void Init(ID3D12Device* device);

		[[nodiscard]] CpuDescriptor Allocate();
		void Free(CpuDescriptor descriptor);

	private:
		void AddHeap();

		ID3D12Device* _device{ nullptr };
		D3D12_DESCRIPTOR_HEAP_TYPE _heapType;
		uint32_t _descriptorsPerHeap;
		uint32_t _descriptorSizeInBytes{ 0 };
		std::vector<TRefCountPtr<ID3D12DescriptorHeap>> _heaps{};
		std::vector<uint32_t> _freeIds{};
	};

	/**
	* ShaderVisibleなグローバルディスクリプタヒープ(bindless)。
	* CBV_SRV_UAVとSamplerの2つだけが存在し、シェーダはResourceDescriptorHeap[index]で直接参照する。
	* インデックスは生成時に1回書き込まれた後は不変で、解放までGPUから常に参照可能。
	*/
	class BindlessHeapD3D12 final
	{
	public:
		BindlessHeapD3D12(D3D12_DESCRIPTOR_HEAP_TYPE heapType, uint32_t capacity);

		BindlessHeapD3D12(const BindlessHeapD3D12&) = delete;
		BindlessHeapD3D12& operator=(const BindlessHeapD3D12&) = delete;

		bool Init(ID3D12Device* device);

		/** bindlessインデックスを割り当てる。対応するCPUハンドルにディスクリプタを書き込んで使う。満杯はアサート(HasFreeSlot で事前判定できる)。 */
		[[nodiscard]] uint32_t AllocateIndex();
		void FreeIndex(uint32_t index);

		/** 先頭 count 個を AllocateIndex の対象から外す(既知の固定番号用。Init 直後・割り当て前に 1 回だけ呼ぶ)。 */
		void ReserveLeadingIndices(uint32_t count);

		/** 次の AllocateIndex が成功するか(容量の小さいサンプラヒープで、満杯を無効ハンドルとして返すための事前判定)。 */
		[[nodiscard]] bool HasFreeSlot() const noexcept { return !_freeIndices.empty() || _nextUnusedIndex < _capacity; }

		[[nodiscard]] D3D12_CPU_DESCRIPTOR_HANDLE GetCpuHandle(uint32_t index) const
		{
			return D3D12_CPU_DESCRIPTOR_HANDLE{ _cpuBase.ptr + static_cast<uint64_t>(index) * _descriptorSizeInBytes };
		}

		/** GPU ハンドル(ClearUnorderedAccessView* のようにシェーダ可視ヒープ側のハンドルを要求する API 用)。 */
		[[nodiscard]] D3D12_GPU_DESCRIPTOR_HANDLE GetGpuHandle(uint32_t index) const
		{
			return D3D12_GPU_DESCRIPTOR_HANDLE{ _heap->GetGPUDescriptorHandleForHeapStart().ptr + static_cast<uint64_t>(index) * _descriptorSizeInBytes };
		}

		[[nodiscard]] ID3D12DescriptorHeap* GetHeap() const noexcept { return _heap.Get(); }

	private:
		D3D12_DESCRIPTOR_HEAP_TYPE _heapType;
		uint32_t _capacity;
		uint32_t _descriptorSizeInBytes{ 0 };
		uint32_t _nextUnusedIndex{ 0 };
		TRefCountPtr<ID3D12DescriptorHeap> _heap{};
		D3D12_CPU_DESCRIPTOR_HANDLE _cpuBase{};
		std::vector<uint32_t> _freeIndices{};
	};
}
