#pragma once
#include <ZnRhi/Rhi.h>
#include <ZnMinimalCore/Memory/RefCountPtr.h>
#include <d3d12.h>

namespace zen
{
	class DeviceD3D12;

	class CommandListD3D12 final : public ICommandList
	{
	public:
		CommandListD3D12() = default;
		CommandListD3D12(const CommandListD3D12&) = delete;
		CommandListD3D12& operator=(const CommandListD3D12&) = delete;

		bool Init(DeviceD3D12& device);

		void Open() override;
		void BeginRenderPass() override;
		void EndRenderPass() override;
		void TransitionBarrier(ITexture* texture, ResourceState before, ResourceState after) override;
		void ClearRenderTarget(ITexture* texture, float r, float g, float b, float a) override;
		void Close() override;

		[[nodiscard]] ID3D12GraphicsCommandList* GetNativeCommandList() const { return _commandList.Get(); }

	private:
		TRefCountPtr<ID3D12CommandAllocator> _commandAllocator{};
		TRefCountPtr<ID3D12GraphicsCommandList> _commandList{};
	};
}