#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnCore/Memory/RefCountPtr.h>

struct ID3D12GraphicsCommandList;

namespace zen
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
		void Transition();

	private:
		TRefCountPtr<ID3D12GraphicsCommandList> _commandList{};
	};

	template<>
	struct ResourceTraits<CommandList>
	{
		using ConcreteType = CommandListD3D12;
	};
}