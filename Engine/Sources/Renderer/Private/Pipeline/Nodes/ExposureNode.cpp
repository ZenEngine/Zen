#include "ExposureNode.h"
#include "../PipelineCommon.h"

#include "../../Post/AutoExposurePass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>

#include <ZnRenderer/Pipeline/RenderPipelineContext.h>
#include <ZnRenderer/RenderViewState.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void ExposureNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// Main では Upscale(+100)の後 = 出力解像度の HDR を計測する(旧 Output と同じ)。DebugView 分岐には Upscale が無く
		// 内部解像度のまま(ヒストグラムは解像度非依存)。DebugView ノード(+200)より前に置く。
		builder.Phase(RenderPhase::AfterPostProcess, 150).Branches(RenderBranchMask::MainAndDebugView)
			.Requires<SceneColorProduct>().Produces<ExposureProduct>();
	}

	ExposureNode::ExposureNode(const RenderPipelineBuildContext& context)
	{
		_autoExposurePass = std::make_unique<AutoExposurePass>(context.device, context.shaders, context.psoCache);
	}

	ExposureNode::~ExposureNode()
	{

	}

	void ExposureNode::BuildGraph(RenderPipelineContext& ctx)
	{
		// 露出は ExposureParams の 1 グループ。値は解決済み(r.AutoExposure=0 の Manual 強制 / r.AutoExposure.Compensation の
		// 加算も同期点で適用済み = ApplyDevelopmentPostProcessOverrides)。ここは CVar を見ない。
		ExposureProduct::Type result{};
		const ExposureParams& exposure{ PostProcessOf(ctx.view).Get<ExposureParams>() };
		if (exposure.mode == ExposureMode::Manual)
		{
			// 物理 EV100 + 補正 → 自動露出と同じ変換(計測空間 → ExposureFromEv100)= Auto/Manual が一致する。
			result.manualExposure = exposure.ManualExposure();
			ctx.Write<ExposureProduct>(result);
			return;
		}
		// カメラカット/シーン差し替え(履歴世代の変化)では適応をやり直す(色履歴と同じ世代で一括無効化)。
		ctx.state.ResetAutoExposureIfEpochChanged(ctx.view.TemporalEpoch());
		result.autoState = _autoExposurePass->AddPasses(ctx.graph, ctx.Read<SceneColorProduct>(), ctx.state.autoExposure, exposure);
		ctx.Write<ExposureProduct>(result);
	}
}
