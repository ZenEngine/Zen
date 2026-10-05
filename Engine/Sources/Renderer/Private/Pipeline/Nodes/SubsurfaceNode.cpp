#include "SubsurfaceNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "SubsurfaceNode.h"

#include "../../Lighting/SubsurfaceScatteringPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/SubsurfaceProfileBuffer.h>
#include <ZnRhi/RhiTypes.h>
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

	void SubsurfaceNode::BuildGraph(RenderFrame& ctx)
	{
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };
		const RGTextureHandle sssDiffuseProduct{ OptionalProduct<SssDiffuseProduct>(ctx) };
		const RGTextureHandle sceneColorIn{ ctx.Read<SceneColorProduct>() };
		const RGTextureHandle sceneDepthIn{ ctx.Read<SceneDepthProduct>() };

		// 自ノードが所有するパス(構築時に生成済み)。パイプラインを引き直す必要はない。
		SubsurfaceScatteringPass* const subsurfacePass{ _subsurfacePass.get() };

		// AddLightingPass が拡散を分離したフレームだけ積む(r.SSS Off / 正射影 / scene 無しは無効ハンドル)。
		if (!sssDiffuseProduct.IsValid() || subsurfacePass == nullptr)
		{
			return;
		}
		// viewmode SssThickness の間、分離バッファには厚みが入っている(放射照度ではない)= ぼかして足さない。
		if (DebugLightingModeFromViewMode(ctx.view.Settings().viewMode) == DebugLightingMode::SssThickness)
		{
			return;
		}
		// IGN の時間位相はテンポラル蓄積が走るフレームだけ回す(SSAO と同じ規約。蓄積無しで回すと肌が毎フレームちらつく)。
		// 方式の選択も同じ判定を使う: 蓄積が走らないビューは円盤のノイズが収束しないので分離型へ落とす(§8.9)。
		const uint32_t temporalNoiseIndex{ TemporalNoiseIndex(ctx.view) };
		const bool temporalAccumulation{ TemporalAccumulationRuns(ctx.view) };
		// プロファイルの表と分離型の核(ライティングと同じもの。CollectNode::PrepareScene が転送済み)。
		const uint32_t profileBufferSrv{ ctx.scene != nullptr
			? ctx.scene->GetSubsurfaceProfiles().SrvIndex() : rhi::InvalidBindlessIndex };
		const uint32_t kernelBufferSrv{ ctx.scene != nullptr
			? ctx.scene->GetSubsurfaceProfiles().KernelSrvIndex() : rhi::InvalidBindlessIndex };
		// シーンカラーへ加算で描き込む(実体は変わらない = 成果を発行し直さない)。
		subsurfacePass->AddPass(ctx.graph, ctx.view, sceneColorIn, sssDiffuseProduct,
			gbufferProduct.textures.baseColor, gbufferProduct.textures.rm, sceneDepthIn, temporalNoiseIndex,
			profileBufferSrv, kernelBufferSrv, SubsurfaceScatteringPass::CurrentBlurSettings(temporalAccumulation));
	}

}
