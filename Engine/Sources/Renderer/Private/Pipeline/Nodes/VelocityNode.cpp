#include "VelocityNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "VelocityNode.h"

#include "../../Post/VelocityPass.h"

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void VelocityNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::BeforeTransparents, 0)
			.Requires<DrawListsProduct>().Requires<SceneDepthProduct>().Requires<MeshletCullProduct>().Optional<PathTracerStateProduct>()
			.Produces<VelocityProduct>();
	}

	VelocityNode::VelocityNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_velocityPass = std::make_unique<VelocityPass>(context.device, context.shaders, context.psoCache);
	}

	VelocityNode::~VelocityNode()
	{

	}

	void VelocityNode::BuildGraph(RenderPipelineContext& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const MeshletCullProduct::Type& meshletCullProduct{ ctx.Read<MeshletCullProduct>() };
		const bool pathTracerActive{ OptionalProduct<PathTracerStateProduct>(ctx).active };
		const RGTextureHandle velocityProduct{ OptionalProduct<VelocityProduct>(ctx) };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		// TAA velocity(動的メッシュ + meshlet 経路)。水パスの前に作る = 水面が RT1 として velocity を書き足せる。
		// TAA が無効でも水パスがあれば(PSO の RT1 契約のため)作る。
		if (pathTracerActive || velocityProduct.IsValid())
		{
			return;
		}
		// Velocity デバッグビューは TAA を切っていても velocity を見たい(モーションブラー/TAA の
		// 入力そのものを確認する枡なので、ここだけは表示モードが生成を要求する)。
		const bool wantedForDebugView{ ctx.view.Settings().viewMode == ViewMode::Velocity };
		if (!wantedForDebugView && !IsTemporalVelocityWanted(EffectiveAaMode(ctx.view))
			&& drawLists.water.empty())
		{
			return;
		}
		ctx.Write<VelocityProduct>(_velocityPass->AddPass(ctx.graph, sceneDepthIn, drawLists.velocity, ctx.view,
			meshletCullProduct.velocityDraw.capacity > 0 ? &meshletCullProduct.velocityDraw : nullptr));
	}

}
