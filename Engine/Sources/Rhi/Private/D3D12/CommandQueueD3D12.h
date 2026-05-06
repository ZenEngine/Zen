#pragma once
#include "CommandListPoolD3D12.h"

namespace zen::rhi
{
	class DeviceD3D12;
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
		CommandQueueD3D12(DeviceD3D12& device, CommandQueueType commandQueueType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		bool Initialize();

		SyncPoint SubmitBatch(std::span<CommandContext*> commandContexts);

		CommandAllocatorD3D12* RentAllocator();
		void ReturnAllocator(CommandAllocatorD3D12* allocator);

		CommandListD3D12* RentCommandList();
		void ReturnCommandList(CommandListD3D12* commandList);

		DeviceD3D12& GetDevice() const { return _device; }
		ID3D12CommandQueue* GetD3D12CommandQueue() const { return _commandQueue.Get(); }

		void ProcessSubmissionQueue();

		uint64_t Signal();
		void WaitIdle();
		uint64_t GetLastSubmittedFenceValue() const
		{
			return _lastSubmittedFenceValue.load(std::memory_order::relaxed);
		}

		bool IsFenceCompleteValue(uint64_t fenceValue)
		{
			return IsFenceComplete(fenceValue);
		}

	private:
		/** GPUが特定のFenceValueになるまでCPUをブロックして待機します。 */
		void WaitForFenceValueOnCpu(uint64_t fenceValue);
		/** 指定されたfenceValueが完了しているかどうかを確認します。 このとき、キャッシュも行います。*/
		bool IsFenceComplete(uint64_t fenceValue);

		DeviceD3D12& _device;
		CommandQueueType _commandQueueType{};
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
		CommandAllocatorPoolD3D12 _allocatorPool;
		CommandListPoolD3D12 _commandListPool;
	};
	template<>
	struct ResourceTraits<CommandQueue>
	{
		using ConcreteType = CommandQueueD3D12;
	};
}
