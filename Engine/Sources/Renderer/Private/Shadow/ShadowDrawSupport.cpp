#include "ShadowDrawSupport.h"
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

// per-view 定数(b1)の生成ミラー(ライト viewProj を transient で供給する)。
#include <Passes/ShadowDepth.VsShadowDepth.g.h>

namespace zen
{
	namespace shadowsupportgen = generated::targets::windows_dx12;

	Span<DrawPacket> CloneShadowPackets(RenderGraph& graph, Span<const DrawPacket> source)
	{
		const Span<DrawPacket> copy{ graph.AllocateFrameArray<DrawPacket>(source.size()) };
		if (!source.empty())
		{
			std::memcpy(copy.data(), source.data(), source.size() * sizeof(DrawPacket));
		}
		for (DrawPacket& packet : copy)
		{
			packet.state.pipeline = rhi::PipelineHandle{};
			packet.state.viewConstants = 0;
		}
		return copy;
	}

	rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj)
	{
		shadowsupportgen::gViewParamsCB perView{};
		perView.viewProj = viewProj;
		perView.invViewProj = Matrix44f::Identity;   // 深度/距離パスでは未使用
		perView.prevViewProj = viewProj;
		perView.prevInvViewProj = Matrix44f::Identity;
		const rhi::TransientAllocation allocation{ device.AllocateTransient(sizeof(perView), 256) };
		std::memcpy(allocation.cpuAddress, &perView, sizeof(perView));
		return allocation.gpuAddress;
	}
}
