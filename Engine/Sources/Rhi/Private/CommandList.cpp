#include <ZnRhi/Rhi.h>
#include "D3D12/CommandListD3D12.h"
#include "D3D12/TextureD3D12.h"
#include "D3D12/DeviceD3D12.h"
#include "D3D12/FenceD3D12.h"

namespace zen::rhi
{
	void CommandQueue::ExecuteCommandLists(std::span<const CommandList*> commandLists)
	{
		ResourceCast(this)->ExecuteCommandLists(commandLists);
	}

	void CommandQueue::Signal(TimelineSemaphore* semaphore, uint64_t fenceValue)
	{
		ResourceCast(semaphore)->Signal(*ResourceCast(this), fenceValue);
	}

	bool Device::CreateCommandList(CommandList** commandList)
	{
		return ResourceCast(this)->CreateCommandList(commandList);
	}

	bool Device::CreateTimelineSemaphore(TimelineSemaphore** semaphore)
	{
		return ResourceCast(this)->CreateTimelineSemaphore(semaphore);
	}

	bool Device::CreateGraphicsPipeline(std::span<std::byte> vertexShaderBinary, std::span<std::byte> pixelShaderBinary, const RasterDesc& desc, Pipeline** pipeline)
	{
		return ResourceCast(this)->CreateGraphicsPipeline(vertexShaderBinary, pixelShaderBinary, desc, pipeline);
	}

	CommandQueue& Device::GetCommandQueue()
	{
		return ResourceCast(this)->GetGraphicsQueue();
	}

	const TextureDesc& Texture::GetDesc() const
	{
		return ResourceCast(this)->GetDesc();
	}

	void CommandList::BeginRenderPass(const RenderPassInfo& renderPassInfo)
	{
		ResourceCast(this)->BeginRenderPass(renderPassInfo);
	}

	void CommandList::EndRenderPass()
	{
		ResourceCast(this)->EndRenderPass();
	}

	void CommandList::PipelineBarrier(MemoryAccess before, MemoryAccess after)
	{
		ResourceCast(this)->PipelineBarrier(before, after);
	}

	void CommandList::Close()
	{
		ResourceCast(this)->Close();
	}

	void TimelineSemaphore::WaitOnCpu(uint64_t fenceValue)
	{
		ResourceCast(this)->WaitOnCpu(fenceValue);
	}
}