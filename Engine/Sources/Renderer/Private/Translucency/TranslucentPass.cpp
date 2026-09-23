#include "TranslucentPass.h"
#include <ZnRenderer/RendererDrawListTags.h>
#include <ZnRenderCore/DrawListTagRegistry.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRhi/Rhi.h>

// パス定数(b2)の生成ミラー。TranslucentPassConstants は ZnShaders/Scene/TranslucentPassConstants.slang の module で、
// それを使う最初のシェーダ(エフェクトのスプライト PS)の生成ヘッダにミラーが出る。
#include <Passes/EffectSprite.PsEffectSprite.g.h>

namespace zen
{
	namespace DrawListTags
	{
		// Renderer モジュールのタグ payout(static init。提出側/消費側はこの const で合流する)。
		const DrawListTag Translucent{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"translucent" }) };
		const DrawListTag Water{ GetDrawListTagRegistry().AcquireTag(StringId{ u8"water" }) };
	}

	RGTextureHandle TranslucentPass::AddPass(RenderGraph& graph, RGTextureHandle sceneColor,
		RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets,
		const RGTextureHandle oceanCopyColor, const RGTextureHandle oceanCopyDepth)
	{
		// b0/b1 は packet が運ぶ。パスは b2(TranslucentPassConstants: シーン深度 SRV = ソフトフェード)を全 packet の前に 1 回だけ設定する。
		if (packets.empty())
		{
			return sceneColor; // 半透明なし = パス自体を積まない(恒常コスト 0)
		}

		struct TranslucentPassData
		{
			RGTextureHandle output{};
			RGTextureSRV depth{};
			Span<const DrawPacket> packets{};
		};
		const TranslucentPassData& pass{ graph.AddRasterPass<TranslucentPassData>(
			u8"Translucent",
			[&](RasterPassBuilder& builder, TranslucentPassData& passData)
			{
				passData.output = builder.UseColorTarget(
					graph.CreateRTV(sceneColor), rhi::RenderTargetAction::Load_Store);
				// 深度は read-only(テストのみ)。半透明は深度を書かない(TranslucencyPass.md §2)。
				(void)builder.UseDepthTarget(graph.CreateDSV(sceneDepth),
					rhi::DepthStencilTargetAction::Load_Store, 0.0f, /*readOnly=*/true);
				// 同じ深度を SRV でも読む(ソフトフェード)。read × read は readUnion で DsvRead + SrvPixel に合成される。
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth), rhi::PipelineAccess::SrvPixel);
				// 海洋 forward の不透明シーンコピー(packet は bindless の安定 SRV で読む。宣言は
				// コピー CS → このパスの状態遷移をグラフ内に張るため)。
				if (oceanCopyColor.IsValid())
				{
					(void)builder.Read(graph.CreateSRV(oceanCopyColor), rhi::PipelineAccess::SrvPixel);
				}
				if (oceanCopyDepth.IsValid())
				{
					(void)builder.Read(graph.CreateSRV(oceanCopyDepth), rhi::PipelineAccess::SrvPixel);
				}
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[device = &_device, width = view.Width(), height = view.Height()](
				const RenderGraphRegistry& registry, const TranslucentPassData& passData, rhi::CommandContext& commandContext)
			{
				generated::targets::windows_dx12::gTranslucentPassCB constants{};
				constants.sceneDepthSrv = registry.GetSrvIndex(passData.depth);
				constants.width = width;
				constants.height = height;
				UploadPassConstants(*device, commandContext, constants);
				// TAA 前の HDR 段 = ジッタあり座標で描く(unjittered 規約は TAA 後オーバーレイのもの)。
				// PSO/b0/b1 は packet が運ぶ(遠→手前ソート済み。GBuffer リストと同じ規約)。
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext);
				}
			}) };
		return pass.output;
	}
}
