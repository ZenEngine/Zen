#pragma once
#include <ZnRhi/Rhi.h>
#include "DescriptorHeapD3D12.h"
#include <ZnCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <vector>
#include <mutex>

struct ID3D12Device;

namespace zen::rhi
{
	class RenderTargetViewD3D12;
	class TextureD3D12;
	class AdapterD3D12;
	class CommandListD3D12;

	class CommandAllocatorD3D12 final
	{
	public:
		CommandAllocatorD3D12(DeviceD3D12& device, D3D12_COMMAND_LIST_TYPE commandListType);

		DeviceD3D12& GetDevice() { return _device; }
		D3D12_COMMAND_LIST_TYPE GetCommandListType() const { return _commandListType; }


		ID3D12CommandAllocator* GetCommandAllocator() const { return _commandAllocator.Get(); }
	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12CommandAllocator> _commandAllocator;
		D3D12_COMMAND_LIST_TYPE _commandListType;
	};

	class CommandAllocatorPool final
	{
	public:
		CommandAllocatorPool() = default;

		ID3D12CommandAllocator* ObtainAllocator(uint64_t completedFenceValue);

	private:
		/**
		* Nvidiaの推奨では、N*T個保持することを推奨されています。 
		* Nはバッファリングされたフレーム数、Tはスレッド数。
		*/
		std::vector<ID3D12CommandAllocator*> _allocators;
		std::mutex _allocatorMutex;
	};

	class CommandQueueD3D12 final : public CommandQueue
	{
	public:
		explicit CommandQueueD3D12(D3D12_COMMAND_LIST_TYPE commandListType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		void ExecuteCommandLists(std::span<const CommandList*> commandLists);
		ID3D12CommandAllocator* ObtainAllocator();

		ID3D12CommandQueue* GetD3D12CommandQueue() const { return _commandQueue.Get(); }

	private:
		D3D12_COMMAND_LIST_TYPE _commandListType{};
		TRefCountPtr<ID3D12CommandQueue> _commandQueue{};

		CommandAllocatorPool _allocatorPool;
	};
	template<>
	struct ResourceTraits<CommandQueue>
	{
		using ConcreteType = CommandQueueD3D12;
	};

	class CommandQueueManagerD3D12 final
	{

	};


	class DeviceD3D12 final : public Device
	{
	public:
		DeviceD3D12(AdapterD3D12& adapter);
		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		ID3D12Device* GetD3D12Device() const noexcept { return _device.Get(); }

		bool CreateCommandList(CommandList** commandList);
		bool CreateTimelineSemaphore(TimelineSemaphore** semaphore);
		bool CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline);

		/** コマンドリストをプールから取得します。 */
		CommandListD3D12* RentCommandList();
		/** プールから取得したコマンドリストを返却します。 */
		void ReturnCommandList(CommandListD3D12*) {}

		TRefCountPtr<TextureD3D12> CreateTextureForSwapChain(ID3D12Resource* swapChainResource) const;

		bool Init();

		AdapterD3D12& GetAdapter() { return _adapter; }
		CommandQueueD3D12& GetGraphicsQueue() { return _graphicsQueue; }

		CpuDescriptorHeapD3D12& GetRtvDescriptorHeap()
		{ 
			return _rtvDescriptorHeap;
		}

		void WaitIdle();

	private:
		AdapterD3D12& _adapter;
		TRefCountPtr<ID3D12Device> _device{};

		// QueueはDeviceが保持している実装が多い。ただO3DEでは、CommandQueueContextにまとめてある。
		CommandQueueD3D12 _graphicsQueue;
		CpuDescriptorHeapD3D12 _rtvDescriptorHeap;
	};

	template<>
	struct ResourceTraits<Device>
	{
		using ConcreteType = DeviceD3D12;
	};
}