#include "CommandListD3D12.h"
#include "DeviceD3D12.h"
#include "TextureD3D12.h"
#include "ViewsD3D12.h"
#include <d3d12.h>
#include <dxgi1_4.h>
#include <algorithm>

namespace zen::rhi
{
	namespace
	{
		struct RenderPassAccessTypePairD3D12
		{
			D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE begin;
			D3D12_RENDER_PASS_ENDING_ACCESS_TYPE    end;
		};

		inline constexpr RenderPassAccessTypePairD3D12 ToD3D12RenderPassAccessType(RenderTargetAction action)
		{
			switch (action)
			{
			case RenderTargetAction::DontLoad_DontStore:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
			case RenderTargetAction::Clear_Store:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE };
			case RenderTargetAction::Load_Store:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_PRESERVE };
			case RenderTargetAction::Clear_DontStore:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR,.end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
			case RenderTargetAction::Load_DontStore:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
			case RenderTargetAction::Clear_Resolve:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_CLEAR, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE };
			case RenderTargetAction::Load_Resolve:
				return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_PRESERVE, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_RESOLVE };
			}
			return RenderPassAccessTypePairD3D12{ .begin = D3D12_RENDER_PASS_BEGINNING_ACCESS_TYPE_DISCARD, .end = D3D12_RENDER_PASS_ENDING_ACCESS_TYPE_DISCARD };
		}

		struct BarrierSyncAccessPairD3D12
		{
			D3D12_BARRIER_SYNC   sync;
			D3D12_BARRIER_ACCESS access;
		};

		inline constexpr BarrierSyncAccessPairD3D12 ToD3D12BarrierAccess(MemoryAccess memoryAccess)
		{
			return {};
		}

		
		inline D3D12_CLEAR_VALUE ToD3D12ClearValue(DXGI_FORMAT dxgiFormat, const LinearColor& color)
		{
			return D3D12_CLEAR_VALUE
			{
				.Format = dxgiFormat,
				.Color = { color.GetR(), color.GetG(), color.GetB(), color.GetA() }
			};
		}

		inline constexpr D3D12_RENDER_PASS_RENDER_TARGET_DESC ToD3D12RenderPassRenderTargetDesc(const RenderPassInfo::ColorAttachment& colorAttachment)
		{
			const RenderPassAccessTypePairD3D12 accessTypes{ ToD3D12RenderPassAccessType(colorAttachment.action) };
			if (colorAttachment.texture)
			{
				RenderTargetViewD3D12* rtv = ResourceCast(colorAttachment.texture)->GetRenderTargetView(colorAttachment.mipLevel, colorAttachment.arraySliceIndex);
				if (rtv)
				{
					return D3D12_RENDER_PASS_RENDER_TARGET_DESC
					{
						.cpuDescriptor = rtv->GetOfflineCpuHandle(),
						.BeginningAccess =
						{
							.Type = accessTypes.begin,
							.Clear =
							{
								.ClearValue = ToD3D12ClearValue(rtv->GetD3D12Desc().Format, colorAttachment.clearColor),
							}
						},
						.EndingAccess =
						{
							.Type = accessTypes.end,
						}
					};
				}
			}
			return {};
		}

		inline constexpr D3D12_RENDER_PASS_DEPTH_STENCIL_DESC ToD3D12RenderPassDepthStencikDesc()
		{
			return D3D12_RENDER_PASS_DEPTH_STENCIL_DESC{};
		}


	}

	CommandListD3D12::CommandListD3D12(DeviceD3D12& device, CommandQueueType commandQueueType)
		: _commandQueueType{ commandQueueType }
	{
		device.GetD3D12Device()->CreateCommandList1(
			0, 
			ToD3D12CommandListType(commandQueueType),
			D3D12_COMMAND_LIST_FLAG_NONE,
			IID_PPV_ARGS(_commandList.GetInitAddress()));
	}

	void CommandListD3D12::Reset(CommandAllocatorD3D12* allocator)
	{
		_commandList->Reset(allocator->GetD3D12CommandAllocator(), nullptr);
	}

	void CommandListD3D12::Close()
	{
		_commandList->Close();
	}

	CommandContextD3D12::~CommandContextD3D12()
	{
		//_commandList->GetDevice().ReturnCommandList(_commandList);
	}

	void CommandContextD3D12::BeginRenderPass(const RenderPassInfo& renderPassInfo)
	{
		D3D12_RENDER_PASS_RENDER_TARGET_DESC renderTargets[MaxSimultaneousRenderTargets];
		const uint32_t numRenderTargets{ (std::min)(renderPassInfo.numColorRenderTargets, MaxSimultaneousRenderTargets) };
		for (uint32_t i = 0; i < numRenderTargets; ++i)
		{
			renderTargets[i] = ToD3D12RenderPassRenderTargetDesc(renderPassInfo.colorRenderTargets[i]);
		}

		GetGraphicsCommandList()->BeginRenderPass(numRenderTargets, renderTargets, nullptr, D3D12_RENDER_PASS_FLAGS::D3D12_RENDER_PASS_FLAG_NONE);
	}

	void CommandContextD3D12::EndRenderPass()
	{
		GetGraphicsCommandList()->EndRenderPass();
	}

	//void CommandContextD3D12::PipelineBarrier(MemoryAccess before, MemoryAccess after)
	//{
	//	const BarrierSyncAccessPairD3D12 beforeSyncAccessPair{ ToD3D12BarrierAccess(before) };
	//	const BarrierSyncAccessPairD3D12 afterSyncAccessPair{ ToD3D12BarrierAccess(after) };

	//	const D3D12_TEXTURE_BARRIER d3d12Barrier
	//	{
	//	};

	//	// D3D12_BARRIER_GROUP
	//	//_commandList->Barrier(0, &barrier);
	//}
}

