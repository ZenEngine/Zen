#pragma once
#include <ZnRhi/Rhi.h>
#include "FenceD3D12.h"
#include "CommandQueueD3D12.h"
#include "DescriptorHeapD3D12.h"
#include <ZnCore/Memory/RefCountPtr.h>
#include <d3d12.h>
#include <vector>
#include <mutex>
#include <queue>
#include <deque>

struct ID3D12Device4;

namespace zen::rhi
{
	class RenderTargetViewD3D12;
	class TextureD3D12;
	class AdapterD3D12;
	class CommandListD3D12;
	class DeviceD3D12;

	inline D3D12_COMMAND_LIST_TYPE ToD3D12CommandListType(CommandQueueType commandQueueType)
	{
		switch (commandQueueType)
		{
		case CommandQueueType::Graphics:
			return D3D12_COMMAND_LIST_TYPE_DIRECT;
		case CommandQueueType::Compute:
			return D3D12_COMMAND_LIST_TYPE_COMPUTE;
		case CommandQueueType::Copy:
			return D3D12_COMMAND_LIST_TYPE_COPY;
		default:
			ZEN_ASSERT_NOENTRY();
			return D3D12_COMMAND_LIST_TYPE_DIRECT;
		}
	}

	class DeviceD3D12 final : public Device
	{
	public:
		DeviceD3D12(AdapterD3D12& adapter);
		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		ID3D12Device4* GetD3D12Device() const noexcept { return _device.Get(); }

		TRefCountPtr<SwapChain> CreateSwapChainImpl(const SwapChainDesc& desc);

		bool CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline);

		TRefCountPtr<CommandContext> RentCommandContext(CommandQueueType queueType);

		CommandAllocatorD3D12* RentCommandAllocator(CommandQueueType queueType);
		void ReturnCommandAllocator(CommandAllocatorD3D12* allocator);

		/** コマンドリストをプールから取得します。 */
		CommandListD3D12* RentCommandList(CommandAllocatorD3D12* allocator);
		/** 
		* プールから取得したコマンドリストを返却します。
		* GPUがコマンドリストの実行を完了してから返却する必要があるため、CommandQueueD3D12::ProcessSubmissionQueueで呼び出されることを想定しています。
		*/
		void ReturnCommandList(CommandListD3D12* commandList);

		TRefCountPtr<TextureD3D12> CreateTextureForSwapChain(ID3D12Resource* swapChainResource);
		TRefCountPtr<TextureD3D12> CreateTextureD3D12(const TextureDesc& desc);

		bool Init();

		AdapterD3D12& GetAdapter() { return _adapter; }
		CommandQueueD3D12& GetCommandQueue(CommandQueueType queueType) { return _queues[static_cast<uint8_t>(queueType)]; }

		CpuDescriptorHeapD3D12& GetRtvDescriptorHeap()
		{ 
			return _rtvDescriptorHeap;
		}

		void WaitIdle();

		void EnqueDeferRelease(RHIResource* resource)
		{
			_deferredDeletionQueue.Enqueue(resource);
		}

		/** 定期的にSubmissionQueueを処理し、GPUが完了したSubmissionのPayloadをリサイクルします。 */
		void ProcessSubmissionQueue();

	private:
		AdapterD3D12& _adapter;
		TRefCountPtr<ID3D12Device4> _device{};

		// QueueはDeviceが保持している実装が多い。ただO3DEでは、CommandQueueContextにまとめてある。
		CommandQueueD3D12 _queues[static_cast<uint8_t>(CommandQueueType::Count)];
		CpuDescriptorHeapD3D12 _rtvDescriptorHeap;

		// 遅延削除するためのキュー。
		class DeferredDeletionQueue final
		{
		public:
			void Enqueue(RHIResource* resourcesToDelete)
			{
				std::lock_guard<std::mutex> lock{ _mutex };
				_resourcesToDelete.push_back(resourcesToDelete);
			};

			void Purge()
			{
				std::lock_guard<std::mutex> lock{ _mutex };
				for (RHIResource* resource : _resourcesToDelete)
				{
					// Enqueue 時点で参照カウントは既に 0 であり、Destroy() の代わりに
					// 遅延削除を行うために直接 delete する。Release() を呼ぶと
					// カウントのアンダーフローが発生するため使用しない。
					delete resource;
				}
				_resourcesToDelete.clear();
			}

		private:
			std::mutex _mutex;
			std::vector<RHIResource*> _resourcesToDelete;
		};

		DeferredDeletionQueue _deferredDeletionQueue;
	};

	template<>
	struct ResourceTraits<Device>
	{
		using ConcreteType = DeviceD3D12;
	};
}