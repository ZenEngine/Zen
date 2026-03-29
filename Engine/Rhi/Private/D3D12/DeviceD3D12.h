#pragma once
#include <ZnRhi/Rhi.h>
#include "DescriptorHeapD3D12.h"
#include "FenceD3D12.h"
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <cstdint>

namespace zen
{
	class TextureD3D12;
	class AdapterD3D12;
	class CommandListD3D12;

	class CommandQueueD3D12 final : public ICommandQueue
	{
	public:
		explicit CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		bool Init(ID3D12Device* device);
		bool InitIdleFence(DeviceD3D12& device);

		// ~ICommandQueue
		void Execute(ICommandList* commandList) override;
		void WaitForIdle() override;
		// ~ICommandQueue

		[[nodiscard]] ID3D12CommandQueue* GetNativeCommandQueue() const { return _commandQueue.Get(); }

	private:
		D3D12_COMMAND_LIST_TYPE _commandListType{};
		TRefCountPtr<ID3D12CommandQueue> _commandQueue{};
		FenceD3D12 _idleFence{};
	};

	class DeviceD3D12 final : public IDevice
	{
	public:
		explicit DeviceD3D12(AdapterD3D12& adapter);
		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		bool Init();

		// ~IDevice
		ICommandList* CreateCommandList() override;
		ISwapChain* CreateSwapChain(const SwapChainDesc& desc) override;
		ICommandQueue* GetGraphicsQueue() override;
		// ~IDevice

		[[nodiscard]] ID3D12Device* GetDevice() const noexcept { return _device.Get(); }
		[[nodiscard]] AdapterD3D12& GetAdapter() { return _adapter; }
		[[nodiscard]] CommandQueueD3D12& GetGraphicsQueueD3D12() { return _graphicsQueue; }
		[[nodiscard]] CpuDescriptorHeapD3D12& GetRtvDescriptorHeap() { return _rtvDescriptorHeap; }

	private:
		AdapterD3D12& _adapter;
		TRefCountPtr<ID3D12Device> _device{};

		// QueueはDeviceが保持している実装が多い。ただO3DEでは、CommandQueueContextにまとめてある。
		CommandQueueD3D12 _graphicsQueue;
		CpuDescriptorHeapD3D12 _rtvDescriptorHeap{ *this, 100, D3D12_DESCRIPTOR_HEAP_TYPE_RTV };
	};
}