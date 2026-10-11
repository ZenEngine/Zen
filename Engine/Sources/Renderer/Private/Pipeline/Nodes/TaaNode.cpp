#include "TaaNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "VelocityNode.h"

#include "../../Post/TaaPass.h"
#include "../../Post/TemporalAntiAliasingPass.h"
#include "../../Post/VelocityPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderCore/TemporalJitter.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/DrawPacket.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Console/Console.h>

namespace zen
{
	namespace
	{
		static CVarInt GCVarTaaMethod(u8"r.TAA.Method", 1,
			u8"TAA の resolve: 0 = 従来(1 パス・固定の混合率)/ 1 = 既定(ディスオクルージョン・蓄積カウンタ・RCAS。Docs/Design/TemporalAntiAliasing.md)");
		static CVarFloat GCVarTaaSharpness(u8"r.TAA.Sharpness", 0.25f,
			u8"TAA の後のシャープン(RCAS)の強さ 0..1。0 = 積まない(r.TAA.Method 1 のみ)");
	}

	void TaaNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforePostProcess, 0)
			.Requires<SceneColorProduct>().Requires<SceneDepthProduct>().Requires<DrawListsProduct>().Requires<MeshletCullProduct>()
			.Optional<PathTracerStateProduct>()
			.Modifies<SceneColorProduct>().ModifiesIfPresent<VelocityProduct>()
			.ProvidesCapability<ITemporalJitterProvider>();
	}

	TaaNode::TaaNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_taaPass = std::make_unique<TaaPass>(context.device, context.shaders, context.psoCache);
		_temporalAntiAliasingPass = std::make_unique<TemporalAntiAliasingPass>(context.device, context.shaders, context.psoCache);
	}

	TaaNode::~TaaNode()
	{
	}

	void* TaaNode::QueryCapability(const StringId capability) noexcept
	{
		static const StringId key{ ITemporalJitterProvider::kCapabilityName };
		return capability == key ? static_cast<ITemporalJitterProvider*>(this) : nullptr;
	}

	ITemporalJitterProvider::Result TaaNode::ResolveTemporalSetup(const Request& request) const noexcept
	{
		Result result{};
		result.renderScale = request.requestedRenderScale; // 内部解像度は r.RenderScale のまま(TAA は等倍蓄積)
		// ここは view を持たない provider コールバック。per-view の AA フラグは呼び出し元
		// (RenderPipeline::ResolveTemporalViewSetup)が先に見て早期 return するので、ここは
		// グローバルの r.AA だけを見る。
		if (GetAaMode() != AaMode::Taa)
		{
			return result; // Off/FXAA/External: ジッタ無し(External は差し替えノードが provider になっているはず)
		}
		const TemporalJitterPixels jitter{ HaltonJitterPixels(request.frameIndex, 8) };
		result.active = true;
		result.pixelX = jitter.x;
		result.pixelY = jitter.y;
		return result;
	}

	void TaaNode::BuildGraph(RenderFrame& ctx)
	{
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		// パストレーサ有効時はスキップ(蓄積が AA を担う。ResolveTemporalViewSetup 側もジッタ注入を止める)。
		if (pathTracerActive || EffectiveAaMode(ctx.view) != AaMode::Taa)
		{
			return;
		}
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const MeshletCullProduct::Type& meshletCullProduct{ ctx.Read<MeshletCullProduct>() };
		RGTextureHandle velocity{ OptionalProduct<VelocityProduct>(ctx) };
		const RGTextureHandle sceneColor{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepth{ ctx.Read<SceneDepthProduct>() };

		// velocity は VelocityNode(水パスの前)が作成済み。未作成(経路差)ならここで作る(VelocityNode は sealed)。
		if (!velocity.IsValid())
		{
			VelocityNode* const velocityNode{ ctx.pipeline.FindNode<VelocityNode>() };
			if (velocityNode == nullptr)
			{
				return;
			}
			MeshletVelocityDraw meshletVelocityDraw{ meshletCullProduct.velocityDraw };
			velocity = ctx.Write<VelocityProduct>(velocityNode->Pass().AddPass(ctx.graph, sceneDepth, drawLists.velocity, ctx.view,
				meshletVelocityDraw.capacity > 0 ? &meshletVelocityDraw : nullptr));
		}
		// 雲合成後の HDR へ履歴を蓄積(トーンマップ前 = 線形色で蓄積が正道)。ジッタの注入と PerView(prevViewProj/jitter)は
		// ViewportRenderer の責務(ここは消費のみ)。
		if (GCVarTaaMethod.Get() == 0)
		{
			ctx.Write<SceneColorProduct>(_taaPass->AddPass(ctx.graph, sceneColor, sceneDepth, velocity, ctx.view, ctx.state.taaHistory, TaaSettings{}));
			return;
		}
		TemporalAntiAliasingInputs inputs{};
		inputs.sceneColor = sceneColor;
		inputs.sceneDepth = sceneDepth;
		inputs.velocity = velocity;
		TemporalAntiAliasingSettings settings{};
		settings.sharpness = GCVarTaaSharpness.Get();
		ctx.Write<SceneColorProduct>(_temporalAntiAliasingPass->AddPasses(ctx.graph, inputs, ctx.view, ctx.state.taaHistory,
			ctx.state.taaAccumulationHistory, settings));
	}
}
