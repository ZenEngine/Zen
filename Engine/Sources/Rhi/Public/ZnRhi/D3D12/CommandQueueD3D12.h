#pragma once
#include <ZnRhi/RhiApi.h>
#include <ZnRhi/RhiTypes.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <Windows.h>
#include <d3d12.h>
#include <ZnCore/Containers/Span.h>
#include <deque>
#include <queue>
#include <vector>
#include <memory>

namespace zen::rhi
{
	class DeviceD3D12;
	class CommandContextD3D12;

	[[nodiscard]] inline D3D12_COMMAND_LIST_TYPE ToD3D12CommandListType(CommandQueueType commandQueueType)
	{
		switch (commandQueueType)
		{
		case CommandQueueType::Compute:
			return D3D12_COMMAND_LIST_TYPE_COMPUTE;
		case CommandQueueType::Copy:
			return D3D12_COMMAND_LIST_TYPE_COPY;
		case CommandQueueType::Graphics:
		default:
			return D3D12_COMMAND_LIST_TYPE_DIRECT;
		}
	}

	class ZNRHI_API FenceD3D12 final
	{
	public:
		FenceD3D12();
		~FenceD3D12();

		FenceD3D12(const FenceD3D12&) = delete;
		FenceD3D12& operator=(const FenceD3D12&) = delete;

		bool Init(ID3D12Device* device);

		void SetEventOnCompletionAndWait(uint64_t fenceValue) const;
		[[nodiscard]] uint64_t GetCompletedValue() const { return _fence->GetCompletedValue(); }
		[[nodiscard]] ID3D12Fence* GetD3D12Fence() const { return _fence.Get(); }

	private:
		TRefCountPtr<ID3D12Fence> _fence{};
		HANDLE _fenceCompleteEvent{ nullptr };
	};

	class ZNRHI_API CommandAllocatorD3D12 final
	{
	public:
		CommandAllocatorD3D12(ID3D12Device* device, CommandQueueType commandQueueType);

		CommandAllocatorD3D12(const CommandAllocatorD3D12&) = delete;
		CommandAllocatorD3D12& operator=(const CommandAllocatorD3D12&) = delete;

		[[nodiscard]] CommandQueueType GetCommandQueueType() const { return _commandQueueType; }
		[[nodiscard]] ID3D12CommandAllocator* GetD3D12CommandAllocator() const { return _commandAllocator.Get(); }

	private:
		TRefCountPtr<ID3D12CommandAllocator> _commandAllocator{};
		CommandQueueType _commandQueueType;
	};

	/**
	* コマンドキュー。Submit/WaitはCPU側単一スレッド前提。
	* フェンスはキューごとに1本のタイムラインで、SubmitごとにSignalして単調増加する。
	*/
	class ZNRHI_API CommandQueueD3D12 final
	{
	public:
		CommandQueueD3D12(DeviceD3D12& device, CommandQueueType commandQueueType);

		CommandQueueD3D12(const CommandQueueD3D12&) = delete;
		CommandQueueD3D12& operator=(const CommandQueueD3D12&) = delete;

		ResultCode Init();

		/**
		* コマンドコンテキストをクローズしてGPUに投入します。
		* コンテキストはこの呼び出しの後すぐにDeviceのプールへ戻り再利用可能になります。
		* (CommandAllocatorのみGPU完了までペイロードとして保持されます)
		*/
		SyncPoint Submit(zen::Span<CommandContextD3D12* const> contexts);

		/** 別キューのSyncPointをGPU側で待機します(CPUはブロックしない)。 */
		void WaitGpu(SyncPoint syncPoint);

		[[nodiscard]] bool IsFenceComplete(uint64_t fenceValue);
		void WaitForFenceValueOnCpu(uint64_t fenceValue);

		/** GPUが完了したSubmissionのCommandAllocatorをプールへ返却します。 */
		void ProcessSubmissions();

		uint64_t Signal();
		void WaitIdle();

		[[nodiscard]] CommandAllocatorD3D12* RentAllocator();
		void ReturnAllocator(CommandAllocatorD3D12* allocator);

		[[nodiscard]] DeviceD3D12& GetDevice() const { return _device; }
		[[nodiscard]] CommandQueueType GetQueueType() const { return _commandQueueType; }
		[[nodiscard]] ID3D12CommandQueue* GetD3D12CommandQueue() const { return _commandQueue.Get(); }
		[[nodiscard]] const FenceD3D12& GetFence() const { return _fence; }
		[[nodiscard]] uint64_t GetLastSubmittedFenceValue() const { return _lastSubmittedFenceValue; }
		/** 次の Signal が返す値(まだ GPU へは出ていない)。記録中のコンテキストが参照する資源の回収境界に使う。 */
		[[nodiscard]] uint64_t GetNextFenceValue() const { return _nextFenceValue; }

	private:
		DeviceD3D12& _device;
		CommandQueueType _commandQueueType;
		TRefCountPtr<ID3D12CommandQueue> _commandQueue{};
		FenceD3D12 _fence{};

		uint64_t _nextFenceValue{ BeginningOfGPUTime };
		uint64_t _lastSubmittedFenceValue{ 0 };

		/** ID3D12Fence::GetCompletedValue()のキャッシュ。遅延更新される。 */
		uint64_t _lastCompletedFenceValue{ 0 };

		struct InFlightSubmission final
		{
			uint64_t fenceValue{ 0 };
			std::vector<CommandAllocatorD3D12*> allocators{};
		};
		std::deque<InFlightSubmission> _inFlightSubmissions{};

		std::vector<std::unique_ptr<CommandAllocatorD3D12>> _allAllocators{};
		std::queue<CommandAllocatorD3D12*> _availableAllocators{};
	};
}
