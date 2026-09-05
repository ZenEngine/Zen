#include "SubsurfaceNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "SubsurfaceNode.h"

#include "../../Lighting/SubsurfaceScatteringPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <cstdint>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void SubsurfaceNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterLighting, 0)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<GBufferProduct>().Optional<SssDiffuseProduct>()
			.Modifies<SceneColorProduct>();
	}

	SubsurfaceNode::SubsurfaceNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_subsurfacePass = std::make_unique<SubsurfaceScatteringPass>(context.device, context.shaders, context.psoCache);
	}

	SubsurfaceNode::~SubsurfaceNode()
	{

	}

	void SubsurfaceNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		const RGTextureHandle sssDiffuseProduct{ OptionalProduct<SssDiffuseProduct>(ctx) };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		SubsurfaceScatteringPass* const subsurfacePass{ ctx.pipeline.FindNode<SubsurfaceNode>() != nullptr ? &ctx.pipeline.FindNode<SubsurfaceNode>()->Pass() : nullptr };

		// AddLightingPass が拡散を分離したフレームだけ積む(r.SSS Off / 正射影 / scene 無しは無効ハンドル)。
		// 出力は新しいシーンカラー実体 = Blackboard を Set し直す(以降のスカイ/半透明/TAA はこちらへ描く)。
		if (!sssDiffuseProduct.IsValid() || subsurfacePass == nullptr)
		{
			return;
		}
		// IGN の時間位相は TAA 有効時だけ回す(SSAO と同じ規約。TAA 無しで回すと肌が毎フレームちらつく)。
		const uint32_t temporalNoiseIndex{ (GetAaMode() == AaMode::Taa)
			? static_cast<uint32_t>(ctx.view.FrameIndex() % 64) : 0u };
		ctx.Write<SceneColorProduct>(subsurfacePass->AddPass(ctx.graph, ctx.view, sceneColorIn, sssDiffuseProduct,
			gbufferProduct.textures.baseColor, gbufferProduct.textures.rm, sceneDepthIn, temporalNoiseIndex));
	}

}
