#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>

struct ID3D12GraphicsCommandList;

namespace zen
{
	class CommandAllocatorD3D12;
	class CommandListD3D12 final : public ICommandList
	{
	public:
		CommandListD3D12(CommandAllocatorD3D12& commandAllocator);
		CommandListD3D12(const CommandListD3D12&) = delete;
		CommandListD3D12& operator=(const CommandListD3D12&) = delete;

		void BeginRenderPass() override;
		void EndRenderPass() override;
		void Close() override;
		void Transition();

	private:
		TRefCountPtr<ID3D12GraphicsCommandList> _commandList{};
	};
}