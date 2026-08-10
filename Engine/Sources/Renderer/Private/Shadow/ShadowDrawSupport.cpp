#include "ShadowDrawSupport.h"
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRhi/Rhi.h>
#include <cstring>

// per-view 定数(b1)の生成ミラー(ライト viewProj を transient で供給する)。
#include <Passes/ShadowDepth.VsShadowDepth.g.h>

namespace zen
{
	namespace shadowsupportgen = generated::targets::windows_dx12;

	rhi::GpuVirtualAddress AllocateShadowViewConstants(rhi::Device& device, const Matrix44f& viewProj)
	{
		shadowsupportgen::gViewParamsCB perView{};
		perView.viewProj = viewProj;
		perView.invViewProj = Matrix44f::Identity;   // 深度/距離パスでは未使用
		perView.prevViewProj = viewProj;
		perView.prevInvViewProj = Matrix44f::Identity;
		perView.invViewProjUnjittered = Matrix44f::Identity; // 深度/距離パスでは未使用
		const rhi::TransientAllocation allocation{ device.AllocateTransient(sizeof(perView), 256) };
		std::memcpy(allocation.cpuAddress, &perView, sizeof(perView));
		return allocation.gpuAddress;
	}

	void ExecuteShadowPackets(rhi::CommandContext& commandContext, const rhi::PipelineHandle basePipeline,
		const Span<const DrawPacket> packets, const ShadowPacketMode mode)
	{
		bool baseActive{ true }; // 呼び出し側が basePipeline を set-once 済みの前提
		for (const DrawPacket& packet : packets)
		{
			if (packet.state.pipeline.IsValid())
			{
				if (mode == ShadowPacketMode::SkipMasked)
				{
					// Masked は専用リスト(ShadowDistance)側で描くパス = ここでは描かない(二重描画防止)。
					continue;
				}
				baseActive = false; // Execute が packet PSO を set する
			}
			else if (!baseActive)
			{
				// 直前の Masked packet が PSO を差し替えている。「洗い済み」packet は PSO を持たない
				// (= Execute はスキップする)ため、ここで共通 PSO へ復帰させる。
				commandContext.SetPipeline(basePipeline);
				baseActive = true;
			}
			packet.Execute(commandContext);
		}
	}
}
