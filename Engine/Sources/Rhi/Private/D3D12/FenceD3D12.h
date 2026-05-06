#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <Windows.h> // @TODO: 削除。handleを前方宣言に変更する
#include <d3d12.h>

struct ID3D12Fence;
struct ID3D12CommandQueue;

namespace zen::rhi
{
	class DeviceD3D12;
	class CommandQueueD3D12;

	class FenceD3D12 final
	{
	public:
		FenceD3D12();

		FenceD3D12(const FenceD3D12&) = delete;
		FenceD3D12& operator=(const FenceD3D12&) = delete;

		~FenceD3D12();

		bool Init(ID3D12Device* device);

		void SetEventOnCompletionAndWait(uint64_t fenceValue) const;
		uint64_t GetCompletedValue() const { return _fence->GetCompletedValue(); }
		ID3D12Fence* GetD3D12Fence() const { return _fence.Get(); }

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
		HANDLE _fenceCompleteEvent;
	};
}