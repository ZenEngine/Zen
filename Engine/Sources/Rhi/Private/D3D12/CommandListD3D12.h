#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

struct ID3D12GraphicsCommandList7;
using ID3D12GraphicsCommandListX = ID3D12GraphicsCommandList7;

namespace zen::rhi
{
	class CommandAllocatorD3D12;
	class CommandListD3D12 final : public CommandList
	{
	public:
		CommandListD3D12(CommandAllocatorD3D12& commandAllocator);
		CommandListD3D12(const CommandListD3D12&) = delete;
		CommandListD3D12& operator=(const CommandListD3D12&) = delete;

		void BeginRenderPass(const RenderPassInfo& renderPassInfo);
		void EndRenderPass();
		void Close();
		void PipelineBarrier(MemoryAccess before, MemoryAccess after);

		ID3D12GraphicsCommandListX* GetD3D12CommandList() const { return _commandList.Get(); }
	private:
		TRefCountPtr<ID3D12GraphicsCommandListX> _commandList{};
	};

	template<>
	struct ResourceTraits<CommandList>
	{
		using ConcreteType = CommandListD3D12;
	};
}