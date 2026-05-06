#include <ZnRhi/Rhi.h>
#include "D3D12/CommandListD3D12.h"
#include "D3D12/TextureD3D12.h"
#include "D3D12/DeviceD3D12.h"
#include "D3D12/FenceD3D12.h"

namespace zen::rhi
{
	SyncPoint CommandQueue::SubmitBatch(std::span<CommandContext*> commandContexts)
	{
		return ResourceCast(this)->SubmitBatch(commandContexts);
	}

	void CommandQueue::WaitOnCpu(SyncPoint syncPoint)
	{
		ResourceCast(this)->WaitOnCpu(syncPoint);
	}

	std::unique_ptr<SwapChain> Device::CreateSwapChain(const SwapChainDesc& desc)
	{
		return ResourceCast(this)->CreateSwapChainImpl(desc);
	}

	CommandContext Device::RentCommandContext(CommandQueueType queueType)
	{
		return ResourceCast(this)->RentCommandContext(queueType);
	}

	bool Device::CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline)
	{
		return ResourceCast(this)->CreateGraphicsPipeline(vertexShaderBinary, pixelShaderBinary, desc, pipeline);
	}

	CommandQueue& Device::GetCommandQueue(CommandQueueType queueType)
	{
		return ResourceCast(this)->GetCommandQueue(queueType);
	}

	const TextureDesc& Texture::GetDesc() const
	{
		return ResourceCast(this)->GetDesc();
	}

	void CommandContext::BeginRenderPass(const RenderPassInfo& renderPassInfo)
	{
		ResourceCast(this)->BeginRenderPass(renderPassInfo);
	}

	void CommandContext::EndRenderPass()
	{
		ResourceCast(this)->EndRenderPass();
	}

	void CommandContext::PipelineBarrier(MemoryAccess before, MemoryAccess after)
	{
		//ResourceCast(this)->PipelineBarrier(before, after);
	}
}