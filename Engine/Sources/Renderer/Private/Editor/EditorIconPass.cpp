#include "EditorIconPass.h"
#include <ZnRenderCore/RenderGraph/RenderGraphRegistry.h>
#include <ZnRenderCore/PassConstants.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRhi/Rhi.h>
#include <ZnCore/AssertionMacros.h>
// パス定数(b2)の生成ミラー(レイアウトは .g.h の static_assert が保証)。
#include <Passes/EditorIcon.PsEditorIcon.g.h>

namespace zen
{
	namespace shadergen = generated::targets::windows_dx12;

	EditorIconPass::EditorIconPass(rhi::Device& device)
		: _device{ device }
	{
		// PSO は持たない: ビルボード PSO は EditorIconFeature が所有し、packet が運ぶ
		// (パスの責務は graph リソース = シーン深度 SRV の供給と実行だけ)。
	}

	EditorIconPass::~EditorIconPass() = default;

	RGTextureHandle EditorIconPass::AddPass(RenderGraph& graph, RGTextureHandle ldrColor,
		RGTextureHandle sceneDepth, RenderView& view, Span<const DrawPacket> packets)
	{
		if (packets.empty())
		{
			return ldrColor; // アイコンなし/表示 OFF = 何もしない(パスも積まない)
		}
		// packet の PSO は EditorIconFeature が view の表示先の形式(LdrOutputFormat)で選んでいる。描く先がそれと違う
		// (8 bit / 10 bit の取り違え)と PSO と RTV の形式が合わない = 契約違反。
		ZEN_CHECK_MSG(graph.GetTextureDesc(ldrColor).format == LdrOutputFormat(view.GetDisplayOutput()),
			u8"EditorIconPass: 描く先の形式が view の表示先の形式(LdrOutputFormat)と違う");

		struct IconPassData
		{
			RGTextureSRV depth{};
			RGTextureHandle output{};
			Span<const DrawPacket> packets{};
		};
		const IconPassData& pass{ graph.AddRasterPass<IconPassData>(
			u8"EditorIcons",
			[&](RasterPassBuilder& builder, IconPassData& passData)
			{
				passData.depth = builder.Read(graph.CreateSRV(sceneDepth));
				passData.output = builder.UseColorTarget(graph.CreateRTV(ldrColor), rhi::RenderTargetAction::Load_Store);
				passData.packets = Span<const DrawPacket>{ packets.data(), packets.size() };
			},
			[device = &_device, viewConstantsVa = view.GetViewConstantsUnjittered()](
				const RenderGraphRegistry& registry, const IconPassData& passData, rhi::CommandContext& commandContext)
			{
				// b2(パス定数)= シーン深度 SRV。全 packet 共通なので set-once。
				shadergen::gEditorIconPassCB constants{};
				constants.depthTextureIndex = registry.GetSrvIndex(passData.depth);
				SetShaderConstants(commandContext, ShaderConstantSlot::View, viewConstantsVa); // b1: PerView(viewProj)
				UploadPassConstants(*device, commandContext, constants);
				for (const DrawPacket& packet : passData.packets)
				{
					packet.Execute(commandContext); // PSO/b0 は packet が運ぶ(奥→手前ソート済み)
				}
			}) };
		return pass.output;
	}
}
