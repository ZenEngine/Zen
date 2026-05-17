#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>
#include <d3d12.h>

using ID3D12GraphicsCommandListX = ID3D12GraphicsCommandList7;

namespace zen::rhi
{
	class CommandAllocatorD3D12;
	class DeviceD3D12;
	class SubmissionPayloadD3D12;

	class CommandListD3D12 final
	{
	public:
		CommandListD3D12(DeviceD3D12& device, CommandQueueType commandQueueType);
		CommandListD3D12(const CommandListD3D12&) = delete;
		CommandListD3D12& operator=(const CommandListD3D12&) = delete;

		void Reset(CommandAllocatorD3D12* allocator);
		void Close();

		ID3D12GraphicsCommandListX* GetD3D12CommandList() const { return _commandList.Get(); }
		CommandQueueType GetCommandQueueType() const { return _commandQueueType; }

	private:
		TRefCountPtr<ID3D12GraphicsCommandListX> _commandList{};
		CommandQueueType _commandQueueType;
	};

	/**
	* CommandContextからCommandQueueにSubmitする際に必要な情報をまとめた構造体。
	*/
	struct RecordedContextD3D12
	{
		CommandAllocatorD3D12* commandAllocator{ nullptr };
		ID3D12CommandList* d3d12CommandList{ nullptr };
		CommandListD3D12* commandList{ nullptr };
	};

	class CommandContextD3D12 final : public CommandContext
	{
	public:
		~CommandContextD3D12();

		void BeginRenderPass(const RenderPassInfo& renderPassInfo);
		void EndRenderPass();
		bool CreateRpsRuntimeDevice(RpsDevice* runtimeDevice) const;
		RpsRuntimeCommandBuffer GetRpsRuntimeCommandBuffer() const;

		CommandListD3D12* GetCommandList() const { return _commandList; }
		ID3D12GraphicsCommandListX* GetGraphicsCommandList() const { return GetCommandList()->GetD3D12CommandList(); }

		/** Submitを行うために必要な情報をまとめ、commandAllocatorを利用不可能にします。 */
		RecordedContextD3D12 FinalizeForSubmit()
		{
			_commandList->Close();

			RecordedContextD3D12 result
			{
				.commandAllocator = _commandAllocator,
				.d3d12CommandList = _commandList->GetD3D12CommandList(),
				.commandList = _commandList
			};
			_commandList = nullptr;
			_commandAllocator = nullptr;

			return result;
		}

	private:
		CommandListD3D12* _commandList{ nullptr };
		CommandAllocatorD3D12* _commandAllocator{ nullptr };

		//SubmissionPayloadD3D12 _submissionPayload;
	};


	template<>
	struct ResourceTraits<CommandContext>
	{
		using ConcreteType = CommandContextD3D12;
	};
}
