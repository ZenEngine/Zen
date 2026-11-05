#include "ExposureNode.h"
#include "../PipelineCommon.h"

#include "../../Post/AutoExposurePass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>

#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/ViewportHistory.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	namespace
	{
		/** プロセス内で単調増加する実時間(秒)。自動露出の適応は実時間で進む(一時停止中も止めない = PlayPause.md §3.3)。 */
		[[nodiscard]] double RealTimeSeconds()
		{
			static const PlatformInstant origin{ PlatformInstant::Now() };
			return origin.ElapsedAsSeconds();
		}
	}

	void ExposureNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// 測光入力は両分岐とも**内部解像度の HDR**(ヒストグラムは解像度非依存)。Bloom 合成前の色(PreBloomSceneColor)が
		// あればそれを、無い分岐(DebugView 等)は SceneColor を測る。Upscale(+100)より前に置き、DebugView ノード(+200)より前。
		builder.Phase(RenderPhase::AfterPostProcess, 50).Branches(RenderBranchMask::MainAndDebugView)
			.Requires<SceneColorProduct>().Optional<PreBloomSceneColorProduct>().Produces<ExposureProduct>();
	}

	ExposureNode::ExposureNode(const RenderPipelineBuildContext& context)
	{
		_autoExposurePass = std::make_unique<AutoExposurePass>(context.device, context.shaders, context.psoCache);
	}

	ExposureNode::~ExposureNode()
	{

	}

	void ExposureNode::BuildGraph(RenderFrame& ctx)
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
		// 測光は Bloom 合成前の HDR(ブルームは輝点周辺に偏るので、合成後を測ると露出とブルーム量が相互依存して揺れる)。
		const RGTextureHandle preBloom{ OptionalProduct<PreBloomSceneColorProduct>(ctx) };
		const RGTextureHandle meteringColor{ preBloom.IsValid() ? preBloom : ctx.Read<SceneColorProduct>() };
		result.autoState = _autoExposurePass->AddPasses(ctx.graph, meteringColor, ctx.state.autoExposure, exposure,
			RealTimeSeconds()); // 適応の経過時間 = 実時間の差(一時停止中も撮影の待ち合わせ中も進む)
		ctx.Write<ExposureProduct>(result);
	}
}
