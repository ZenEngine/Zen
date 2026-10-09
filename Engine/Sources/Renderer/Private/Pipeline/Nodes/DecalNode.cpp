#include "DecalNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"

#include "../../GBuffer/DecalPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/MaterialSystem.h> // デカールのマテリアルのパラメータバッファ
#include <ZnRenderer/RenderScene.h> // ユニティ再グループで露呈した include 漏れ(DecalPass::AddPass が RenderScene の完全型を要る)
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void DecalNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		builder.Phase(RenderPhase::AfterGBuffer, 10).Requires<GBufferProduct>().Modifies<GBufferProduct>(); // Shadow(0)の後
	}

	DecalNode::DecalNode(const RenderPipelineBuildContext& context)
		: _device{ context.device }
	{
		_decalPass = std::make_unique<DecalPass>(context.device, context.shaders, context.psoCache);
	}

	DecalNode::~DecalNode()
	{

	}

	void DecalNode::BuildGraph(RenderFrame& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };

		// G-Buffer 生成直後(まだ誰も読んでいない区間)にデカールを合成する。SSAO は G-Buffer 法線を
		// 読むため、法線を書き換える本パスは必ず SSAO より前。可視デカール 0 個は内部で no-op。
		if (ctx.scene == nullptr || _decalPass == nullptr || GCVarDecal.Get() == 0)
		{
			return;
		}
		_decalPass->AddPass(ctx.graph, gbufferProduct.textures, ctx.view, ctx.scene->GetDecalFeature(),
			ctx.scene->GetMaterialSystem().GraphRef(ctx.graph), ctx.frameIndex);
	}

}
