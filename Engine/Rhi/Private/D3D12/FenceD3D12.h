#pragma once
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <cstdint>
#include <Windows.h> // @TODO: 削除。handleを前方宣言に変更する

struct ID3D12Fence;
namespace zen
{
	class DeviceD3D12;
	class FenceD3D12 final
	{
	public:
		FenceD3D12(DeviceD3D12& device);

		FenceD3D12(const FenceD3D12&) = delete;
		FenceD3D12& operator=(const FenceD3D12&) = delete;

		~FenceD3D12();

		uint64_t GetCompletedValue() const { return 0; }

		void Signal(uint64_t fenceValue);

		void CpuWait(uint64_t fenceValue);

		ID3D12Fence* GetFence() const { return _fence.Get(); }

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
		HANDLE _fenceCompleteEvent;
	};
}