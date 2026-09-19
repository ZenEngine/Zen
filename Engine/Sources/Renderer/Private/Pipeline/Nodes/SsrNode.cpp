#include "SsrNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "SsrNode.h"

#include "../../Lighting/SsrPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderPipeline.h> // ユニティ再グループで露呈した include 漏れ
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void SsrNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeLighting, 10).Requires<GBufferProduct>().Produces<SsrProduct>();
	}

	SsrNode::SsrNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_ssrPass = std::make_unique<SsrPass>(context.device, context.shaders, context.psoCache);
	}

	SsrNode::~SsrNode()
	{

	}

	void SsrNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };

		SsrPass* const ssrPass{ ctx.pipeline.FindNode<SsrNode>() != nullptr ? &ctx.pipeline.FindNode<SsrNode>()->Pass() : nullptr };

		// SSR は前フレームの最終 HDR を色ソースにする(SsrPass 内の履歴)。ミス時はライティング側で
		// ローカルプローブ→スカイへフォールバックするので、有効化しても絵が破綻しない層構造。
		// ssrPass == nullptr は enableSsr=false のパイプライン(プレビュー等)。
		// 正射影ビューは Hi-Z 行進の線形化(near÷depth)・近平面クリップ・厚み判定が透視前提なので積まない。
		if (ssrPass == nullptr || ctx.scene == nullptr || GCVarSsr.Get() == 0
			|| !ctx.view.Settings().IsShown(ShowFlags::Ssr) || IsOrthographicView(ctx.view))
		{
			return;
		}
		const SsrInputs inputs{ gbufferProduct.textures.depth, gbufferProduct.textures.normal, gbufferProduct.textures.rm };
				ctx.Write<SsrProduct>(ssrPass->AddPasses(ctx.graph, ctx.view, inputs, ctx.width, ctx.height,
			ctx.state.ssrColorHistory, ctx.state.ssrHistory));
	}

}
