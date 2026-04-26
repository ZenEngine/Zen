#pragma once
#include <ZnCore/Memory/RefCountPtr.h>
#include <ZnRhi/Rhi.h>
#include <cstdint>
#include <Windows.h> // @TODO: 削除。handleを前方宣言に変更する

struct ID3D12Fence;
namespace zen::rhi
{
	class DeviceD3D12;
	class CommandQueueD3D12;
	class FenceD3D12 final : public TimelineSemaphore
	{
	public:
		FenceD3D12(DeviceD3D12& device);

		FenceD3D12(const FenceD3D12&) = delete;
		FenceD3D12& operator=(const FenceD3D12&) = delete;

		~FenceD3D12();

		void Signal(CommandQueueD3D12& commandQueue, uint64_t fenceValue);

		void WaitOnCpu(uint64_t fenceValue);

		ID3D12Fence* GetFence() const { return _fence.Get(); }

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
		HANDLE _fenceCompleteEvent;
	};

	template<>
	struct ResourceTraits<TimelineSemaphore>
	{
		using ConcreteType = FenceD3D12;
	};
}