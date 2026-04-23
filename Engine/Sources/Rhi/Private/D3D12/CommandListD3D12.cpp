#include "CommandListD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "ViewsD3D12.h"
#include <d3d12.h>

namespace zen
{
	namespace
	{
		// @TODO
		inline constexpr D3D12_BARRIER_LAYOUT ToNative(AccessType accessType)
		{
			return D3D12_BARRIER_LAYOUT_PRESENT;
		}
	}

	CommandListD3D12::CommandListD3D12(CommandAllocatorD3D12& commandAllocator)
	{
		DeviceD3D12& device{ commandAllocator.GetDevice() };
		device.GetDevice()->CreateCommandList(
			0, 
			commandAllocator.GetCommandListType(),
			commandAllocator.GetCommandAllocator(),
			nullptr, 
			IID_PPV_ARGS(_commandList.GetInitAddress()));
	}

	void CommandListD3D12::BeginRenderPass(const RenderPassInfo& renderPassInfo)
	{
		D3D12_CPU_DESCRIPTOR_HANDLE rtvDescriptors[D3D12_SIMULTANEOUS_RENDER_TARGET_COUNT];

		for (size_t i = 0; i < renderPassInfo.colorRenderTargets.size(); ++i)
		{
			//ResourceCast(renderPassInfo.colorRenderTargets[i].texture)->GetRenderTargetView(0);
		}
		//_commandList->OMSetRenderTargets(1, rtvDescriptors, false, nullptr);
		//_commandList->ClearRenderTargetView();
		//_commandList->ClearDepthStencilView();
	}

	void CommandListD3D12::EndRenderPass()
	{
	}

	void CommandListD3D12::Close()
	{
		_commandList->Close();
	}

	void CommandListD3D12::Transition()
	{
		D3D12_TEXTURE_BARRIER barrier
		{

		};
	}
}

