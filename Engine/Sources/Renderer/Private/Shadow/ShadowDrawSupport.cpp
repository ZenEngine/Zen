#include "ShadowDrawSupport.h"
#include <ZnRenderer/PsoCache.h>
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

	namespace
	{
		template<typename Desc>
		void ApplyShadowCullingImpl(Desc& desc, const ShadowCullVariant variant)
		{
			desc.raster.cullMode = variant == ShadowCullVariant::TwoSided ? rhi::CullMode::None : rhi::CullMode::Back;
			// ライト基底が鏡映なので本描画(非鏡映 = 反時計回りが表)と逆。理由はヘッダの ApplyShadowCulling。
			desc.raster.frontCounterClockwise = variant == ShadowCullVariant::SingleSidedMirrored;
		}
	}

	void ApplyShadowCulling(rhi::GraphicsPipelineDesc& desc, const ShadowCullVariant variant)
	{
		ApplyShadowCullingImpl(desc, variant);
	}

	void ApplyShadowCulling(rhi::MeshPipelineDesc& desc, const ShadowCullVariant variant)
	{
		ApplyShadowCullingImpl(desc, variant);
	}

	ShadowPipelineSet CreateShadowPipelineSet(PsoCache& psoCache, const rhi::GraphicsPipelineDesc& base)
	{
		ShadowPipelineSet set{};
		for (uint8_t i{ 0 }; i < static_cast<uint8_t>(ShadowCullVariant::Count); ++i)
		{
			rhi::GraphicsPipelineDesc desc{ base };
			ApplyShadowCulling(desc, static_cast<ShadowCullVariant>(i));
			set.pipelines[i] = psoCache.GetOrCreate(desc);
		}
		return set;
	}

	void ExecuteShadowPackets(rhi::CommandContext& commandContext, const ShadowPipelineSet& basePipelines,
		const Span<const DrawPacket> packets, const ShadowPacketMode mode)
	{
		// 現在設定されている共通 PSO の種類(-1 = 未設定 or packet の自前 PSO が居座っている)。
		int32_t current{ -1 };
		for (const DrawPacket& packet : packets)
		{
			if (packet.state.pipeline.IsValid())
			{
				if (mode == ShadowPacketMode::SkipMasked)
				{
					// Masked は専用リスト(ShadowDistance)側で描くパス = ここでは描かない(二重描画防止)。
					continue;
				}
				current = -1; // Execute が packet PSO を set する
			}
			else
			{
				// 「洗い済み」packet は PSO を持たない(= Execute はスキップする)ので、sortKey の種類の共通 PSO を設定する。
				const uint64_t key{ packet.sortKey < static_cast<uint64_t>(ShadowCullVariant::Count) ? packet.sortKey : 0u };
				const int32_t variant{ static_cast<int32_t>(key) };
				if (variant != current)
				{
					commandContext.SetPipeline(basePipelines.pipelines[variant]);
					current = variant;
				}
			}
			packet.Execute(commandContext);
		}
	}
}
