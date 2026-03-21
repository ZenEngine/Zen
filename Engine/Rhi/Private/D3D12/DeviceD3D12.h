#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <d3d12.h>

struct ID3D12Device;

namespace zen
{
	class CommandQueueD3D12 final : public ICommandQueue
	{
	public:
		explicit CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		void Execute();
	private:
		D3D12_COMMAND_LIST_TYPE _commandListType{};
		TRefCountPtr<ID3D12CommandQueue> _commandQueue{};
	};

	class DeviceD3D12 final : public IDevice
	{
	public:
		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		ID3D12Device* GetDevice() const noexcept { return _device.Get(); }

		bool CreateTextureForSwapChain(ID3D12Resource* swapChainResource);

		bool Init();

	private:
		TRefCountPtr<ID3D12Device> _device{};

		// QueueはDeviceが保持している実装が多い。ただO3DEでは、CommandQueueContextにまとめてある。
		//CommandQueueD3D12 _commandQueue{};
	};
}