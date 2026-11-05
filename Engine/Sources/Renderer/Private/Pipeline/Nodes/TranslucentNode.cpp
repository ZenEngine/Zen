#include "TranslucentNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include "../../Translucency/TranslucentPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void TranslucentNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 20)
			.Requires<DrawListsProduct>().Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Optional<PathTracerStateProduct>()
			// ライティングを受ける粒(Renderer.Lit)の照明資源(無ければ無効 index のまま = 太陽 / 影 / ライトの項が落ちる)。
			.Optional<ShadowMapsProduct>().Optional<LightInputsProduct>().Optional<ClusterGridProduct>().Optional<CloudShadowProduct>().Optional<HairShadowMapsProduct>()
			.Optional<SunTransmittanceProduct>().Optional<ProbeBakeProduct>() /* GI プローブボリューム(半透明の環境光。LitTranslucency.md §2.5) */
			.Modifies<SceneColorProduct>()
			.Produces<SeparateTranslucencyProduct>(); // DOF 後に合成する半透明の層(TranslucentAfterDof リストがあるときだけ。TranslucencyPass.md §10)
	}

	TranslucentNode::TranslucentNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_translucentPass = std::make_unique<TranslucentPass>(context.device);
	}

	TranslucentNode::~TranslucentNode()
	{

	}

	void TranslucentNode::BuildGraph(RenderFrame& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		// PT 有効時はスキップ(PT が全経路を描く。ラスタの半透明を上乗せすると二重になる)。
		if (pathTracerActive || (drawLists.translucent.empty() && drawLists.translucentAfterDof.empty()))
		{
			return;
		}
		const TranslucentLightingInputs lighting{ GatherTranslucentLightingInputs(ctx) };
		if (!drawLists.translucent.empty())
		{
			ctx.Write<SceneColorProduct>(_translucentPass->AddPass(ctx.graph, sceneColorIn, sceneDepthIn, ctx.view, drawLists.translucent, lighting));
		}
		// DOF 後に合成する半透明は別の層へ(同じ位置・同じ照明資源。合成は PostProcess が DOF / MB の後に行う)。
		if (!drawLists.translucentAfterDof.empty())
		{
			ctx.Write<SeparateTranslucencyProduct>(_translucentPass->AddSeparateLayerPass(ctx.graph, sceneDepthIn, ctx.view,
				drawLists.translucentAfterDof, lighting));
		}
	}

}
