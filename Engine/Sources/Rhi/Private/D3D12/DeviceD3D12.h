#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnRhi/ObjectPool.h>
#include "FenceD3D12.h"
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
	class CommandQueueD3D12;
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

	class CommandAllocatorD3D12 final
	{
	public:
		CommandAllocatorD3D12(DeviceD3D12& device, CommandQueueType commandQueueType);

		DeviceD3D12& GetDevice() { return _device; }

		CommandQueueType GetCommandQueueType() const { return _commandQueueType; }
		ID3D12CommandAllocator* GetD3D12CommandAllocator() const { return _commandAllocator.Get(); }

	private:
		DeviceD3D12& _device;
		TRefCountPtr<ID3D12CommandAllocator> _commandAllocator;
		CommandQueueType _commandQueueType;
	};

	/**
	* サブミットごとにライフタイムを管理するペイロード。
	* 例えば、CommandAllocatorは、サブミットしてからGPUが完了するまで返却できないため
	* SubmissionPayloadD3D12がCommandAllocatorの返却を管理します。
	*/
	class SubmissionPayloadD3D12 final
	{
	public:
		SubmissionPayloadD3D12() = default;

		void Recycle(CommandQueueD3D12& commandQueue);

		void AddCommandAllocator(CommandAllocatorD3D12* allocator) { _allocatorsToReturn.push_back(allocator); }

	private:
		std::vector<CommandAllocatorD3D12*> _allocatorsToReturn{};
	};

	class CommandQueueD3D12 final : public CommandQueue
	{
	public:
		CommandQueueD3D12(DeviceD3D12& device, D3D12_COMMAND_LIST_TYPE commandListType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		SyncPoint SubmitBatch(std::span<CommandContext*> commandContexts);

		CommandAllocatorD3D12* RentAllocator();
		void ReturnAllocator(CommandAllocatorD3D12* allocator);

		CommandListD3D12* RentCommandList();
		void ReturnCommandList(CommandListD3D12* commandList);

		DeviceD3D12& GetDevice() const { return _device; }
		ID3D12CommandQueue* GetD3D12CommandQueue() const { return _commandQueue.Get(); }

		void ProcessSubmissionQueue();

		void WaitOnCpu(SyncPoint syncPoint);

	private:
		bool Initialize(DeviceD3D12& device);
		void WaitForFenceValueOnCpu(uint64_t fenceValue);

		DeviceD3D12& _device;
		D3D12_COMMAND_LIST_TYPE _commandListType{};
		TRefCountPtr<ID3D12CommandQueue> _commandQueue{};
		FenceD3D12 _fence;

		uint64_t _nextFenceValue{ beginningOfGPUTime };

		/** 
		* 最後にSignalした値（GPUに投げた）。
		* CPUだけが書き込みます。 
		*/
		std::atomic<uint64_t> _lastSubmittedFenceValue{};

		/**
		 * キャッシュされたGPU完了フェンス値。
		 *
		 * ID3D12Fence::GetCompletedValue() の結果を保持するためのもので、
		 * 毎回APIを呼ばないための最適化目的で使用する。
		 *
		 * 値は遅延更新される可能性があり、常に最新とは限らない。
		 * 必要に応じて GetCompletedValue() を呼び出して更新すること。
		 */
		uint64_t _lastCompletedFenceValue{};

		struct InFlightSubmission final
		{
			/** Submitされた際のFenceValue */
			uint64_t fenceValue{ beginningOfGPUTime };
			SubmissionPayloadD3D12 payload{};
		};

		/** CPU側からSubmitし、GPU側で処理中であるPayloadのまとまり。 */
		std::deque<InFlightSubmission> _inFlightSubmissions;

		/**
		* コマンドアロケータのプール
		* MiniEngineとは異なり、FenceValueを管理するのはCommandQueueD3D12側に任せて、
		* CommandAllocatorPoolは単純にCommandAllocatorのプールとして機能させる設計にしています。
		*/
		TObjectPool<CommandAllocatorD3D12> _allocatorPool;
		TObjectPool<CommandListD3D12> _commandListPool;
	};
	template<>
	struct ResourceTraits<CommandQueue>
	{
		using ConcreteType = CommandQueueD3D12;
	};

	class DeviceD3D12 final : public Device
	{
	public:
		DeviceD3D12(AdapterD3D12& adapter);
		DeviceD3D12(const DeviceD3D12&) = delete;
		DeviceD3D12& operator=(const DeviceD3D12&) = delete;

		ID3D12Device4* GetD3D12Device() const noexcept { return _device.Get(); }

		bool CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline);

		CommandAllocatorD3D12* RentCommandAllocator(CommandQueueType queueType);
		void ReturnCommandAllocator(CommandAllocatorD3D12* allocator);

		/** コマンドリストをプールから取得します。 */
		CommandListD3D12* RentCommandList(CommandAllocatorD3D12* allocator);
		/** プールから取得したコマンドリストを返却します。 */
		void ReturnCommandList(CommandListD3D12*) {}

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

		void EnqueDeferRelease(DeviceResource* resource)
		{
			//_deferredDeletionQueue.Enqueue(resource);
		}

	private:
		AdapterD3D12& _adapter;
		TRefCountPtr<ID3D12Device4> _device{};

		// QueueはDeviceが保持している実装が多い。ただO3DEでは、CommandQueueContextにまとめてある。
		CommandQueueD3D12 _queues[static_cast<uint8_t>(CommandQueueType::Count)];
		CpuDescriptorHeapD3D12 _rtvDescriptorHeap;

		struct DeferredDeletionEntry final
		{
			// いつ削除するかのFenceValue。GPUがこの値を超えたら削除していい。
			uint64_t fenceValue;
			// 削除するリソース。ID3D12Resourceなど、GPUに関連するリソースを想定。
			DeviceResource* resourcesToDelete;
		};

		// 遅延削除するためのキュー。
		class DeferredDeletionQueue final
		{
		public:
			void Enqueue(CommandQueueType queueType, uint64_t fenceValue, DeviceResource* resourcesToDelete)
			{
				std::lock_guard<std::mutex> lock{ _mutex };
				//_queue.push({ fenceValue, std::move(resourcesToDelete) });
			};

			void Purge(uint64_t completedFenceValues[static_cast<uint8_t>(CommandQueueType::Count)])
			{
				std::lock_guard<std::mutex> lock{ _mutex };
			}

		private:
			std::mutex _mutex;
			std::vector<DeferredDeletionEntry> _queue;
		};

		DeferredDeletionQueue _deferredDeletionQueue;
	};

	template<>
	struct ResourceTraits<Device>
	{
		using ConcreteType = DeviceD3D12;
	};
}