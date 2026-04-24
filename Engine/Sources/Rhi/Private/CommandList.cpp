#include <ZnRhi/Rhi.h>
#include "D3D12/CommandListD3D12.h"
#include "D3D12/TextureD3D12.h"
#include "D3D12/DeviceD3D12.h"

namespace zen
{
	void CommandQueue::ExecuteCommandLists(std::span<const CommandList*> commandLists)
	{
		ResourceCast(this)->ExecuteCommandLists(commandLists);
	}

	bool Device::CreateCommandList()
	{
		return ResourceCast(this)->CreateCommandList();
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

	void CommandList::Close()
	{
		ResourceCast(this)->Close();
	}
}