#include "VelocityNode.h"
#include "../PipelineCommon.h"
#include "../InternalProducts.h"
#include "PathTracerNode.h"

#include "../../Post/VelocityPass.h"

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/RenderPipeline.h>
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/MotionBlurParams.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void VelocityNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// AfterGBuffer+20: Decal(10)の後・SSAO(50)/SSR(BeforeLighting+10)の前。深度は G-Buffer の深度(= 以後の SceneDepth と同じ実体)に
		// depth EQUAL で描く。履歴再投影の消費者(SSR の反射面 / 交点の色・TAA・DOF/MB・外部アップスケーラ)が全員この成果を読める位置。
		builder.Phase(RenderPhase::AfterGBuffer, 20)
			.Requires<DrawListsProduct>().Requires<GBufferProduct>().Requires<MeshletCullProduct>()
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

	bool VelocityNode::IsWanted(const RenderFrame& ctx, const DrawListsProduct::Type& drawLists)
	{
		const RenderView& view{ ctx.view };
		const RenderViewSettings& settings{ view.Settings() };
		// Velocity デバッグビューは TAA を切っていても velocity を見たい(モーションブラー/TAA の
		// 入力そのものを確認する枡なので、ここだけは表示モードが生成を要求する)。
		if (settings.viewMode == ViewMode::Velocity)
		{
			return true;
		}
		// TAA / 外部アップスケーラ(履歴の再投影)。
		if (IsTemporalVelocityWanted(EffectiveAaMode(view)))
		{
			return true;
		}
		// 水面 forward は RT1 として velocity を書き足す(PSO の RT1 契約のため TAA が無効でも作る)。
		if (!drawLists.water.empty())
		{
			return true;
		}
		// モーションブラー(TAA Off / FXAA でも速度が要る)。正射影ではポストが積まないので要らない。
		const bool orthographic{ IsOrthographicView(view) };
		if (!orthographic && settings.IsShown(ShowFlags::MotionBlur) && PostProcessOf(view).Get<MotionBlurParams>().IsActive())
		{
			return true;
		}
		// SSR / RT 反射のテンポラル蓄積(反射面の再投影と交点の前フレーム色)。動体の反射面・映り込みがカメラ再投影だけだと
		// 履歴が隣の物の色を拾ってゴーストになる。
		if (!orthographic && ctx.scene != nullptr && settings.IsShown(ShowFlags::Ssr)
			&& (GCVarSsr.Get() != 0 || GCVarReflectionsMode.Get() != 0))
		{
			return true;
		}
		return false;
	}

	void VelocityNode::BuildGraph(RenderFrame& ctx)
	{
		const DrawListsProduct::Type& drawLists{ ctx.Read<DrawListsProduct>() };
		const MeshletCullProduct::Type& meshletCullProduct{ ctx.Read<MeshletCullProduct>() };
		const GBufferProduct::Type& gbufferProduct{ ctx.Read<GBufferProduct>() };

		// パストレーサがこのフレームを置き換えるなら velocity の消費者は居ない(PathTracerState は後段の成果なので
		// 静的判定 WouldOverride で見る。RT シーン未準備で PT が走らなかったフレームは TAA / ポストの作り直し経路が補う)。
		const PathTracerNode* const pathTracer{ ctx.pipeline.FindNode<PathTracerNode>() };
		if (pathTracer != nullptr && pathTracer->WouldOverride())
		{
			return;
		}
		if (!IsWanted(ctx, drawLists))
		{
			return;
		}
		ctx.Write<VelocityProduct>(_velocityPass->AddPass(ctx.graph, gbufferProduct.textures.depth, drawLists.velocity, ctx.view,
			meshletCullProduct.velocityDraw.capacity > 0 ? &meshletCullProduct.velocityDraw : nullptr));
	}

}
