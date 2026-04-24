#include "CommandListD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "ViewsD3D12.h"
#include <d3d12.h>
#include <algorithm>

namespace zen
{
	namespace
	{
		struct RenderPassAccessTypePairD3D12
		{
			D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE begin;
			D3D12_RENDER_PASS_ENDING_ACCESS_TYPE    end;
		};

		inline constexpr RenderPassAccessTypePairD3D12 ToNative(RenderTargetAction action)
		{
			switch (action)
			{
			case RenderTargetAction::DontLoad_DontStore:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
			case RenderTargetAction::Clear_Store:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE };
			default:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
			}
		}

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
		D3D12_RENDER_PASS_RENDER_TARGET_DESC renderTargets[MaxSimultaneousRenderTargets]{};
		const uint32_t numRenderTargets{ (std::min)(static_cast<uint32_t>(renderPassInfo.colorRenderTargets.size()), MaxSimultaneousRenderTargets) };
		for (uint32_t i = 0; i < numRenderTargets; ++i)
		{
			//renderTargets[i].cpuDescriptor = ResourceCast(renderPassInfo.colorRenderTargets[i].texture)->GetRenderTargetView(0);
		}
		D3D12_RENDER_PASS_DEPTH_STENCIL_DESC depthStencil{};
		_commandList->BeginRenderPass(numRenderTargets, renderTargets, &depthStencil, D3D12_RENDER_PASS_FLAGS::D3D12_RENDER_PASS_FLAG_NONE);
	}

	void CommandListD3D12::EndRenderPass()
	{
		_commandList->EndRenderPass();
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

