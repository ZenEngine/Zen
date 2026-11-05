#include "TonemapNode.h"
#include "../PipelineCommon.h"

#include "../../Post/TonemapPass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>
#include <ZnCore/Console/Console.h>

namespace zen
{
	// 出力のディザ(Docs/Design/HdrOutput.md §12)。SDR の FinalColor へ丸める直前に、符号化後の空間で ±1 段の三角分布を足す。
	static CVarInt GCVarOutputDither(u8"r.Output.Dither", 1,
		u8"SDR 出力のディザ: 0 = 無し / 1 = ブルーノイズの三角分布 ±1 段(1 段 = 出力の bit 数。8 bit = 1/255・10 bit = 1/1023)");
	// 既定は固定の模様(止まった画面は前後のフレームで同じ画 = フレーム間の比較・撮影の道具の前提を崩さない)。ずらすかは実機で見て決める。
	static CVarBool GCVarOutputDitherAnimate(u8"r.Output.Dither.Animate", false,
		u8"ディザの模様をフレーム番号でずらす(既定 false = 固定の模様。どちらでも同じフレームは同じ画)");

	void TonemapNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// 入力は OutputColor(出力解像度の HDR。Upscale の成果)= 内部解像度の SceneColor は読まない。
		builder.Phase(RenderPhase::BeforeOutput, 10).Branches(RenderBranchMask::Main)
			.Requires<OutputColorProduct>().Requires<ExposureProduct>().Optional<LocalExposureProduct>()
			.Produces<FinalColorProduct>().Produces<HdrOutputColorProduct>();
	}

	TonemapNode::TonemapNode(const RenderPipelineBuildContext& context)
	{
		_tonemapPass = std::make_unique<TonemapPass>(context.device, context.shaders, context.psoCache);
	}

	TonemapNode::~TonemapNode()
	{

	}

	void TonemapNode::BuildGraph(RenderFrame& ctx)
	{
		RenderGraph& graph{ ctx.graph };
		// OutputColor = 出力解像度(Upscale の成果)。
		const uint32_t width{ ctx.outputWidth };
		const uint32_t height{ ctx.outputHeight };
		const RGTextureHandle sceneColor{ ctx.Read<OutputColorProduct>().color };
		const ExposureProduct::Type& exposure{ ctx.Read<ExposureProduct>() };
		// ローカル露出(任意)。成果が無い / 無効 = 従来どおり(LocalExposure ノードが無い構成・強度 0 のフレーム)。
		const LocalExposureProduct::Type* const localExposure{ ctx.TryRead<LocalExposureProduct>() };
		// トーンマップ直前の見た目(グレード・ビネット・色収差)= view の解決済みポストプロセス(Docs/Design/ColorGrading.md)。
		const PostProcessSnapshot& postProcess{ PostProcessOf(ctx.view) };
		TonemapLook look{};
		look.grading = postProcess.Get<ColorGradingParams>();
		look.vignette = postProcess.Get<VignetteParams>();
		look.chromaticAberration = postProcess.Get<ChromaticAberrationParams>();

		// ---- トーンマップ(ACES 2.0 / GT / UCS)。露出は ExposureNode の成果(設定は持たない)。
		//      FXAA は独立ノード(Fxaa)= Tonemap を差し替えても AA は残る。 ----
		const DisplayOutput& display{ ctx.view.GetDisplayOutput() };
		if (!display.IsHdr())
		{
			// SDR 表示: sRGB の LDR(α 未使用)= FinalColor。形式は表示先の bit 数(8 / 10。LdrOutputFormat)。
			// 出力のディザ(HdrOutput.md §12): 最後の量子化(FinalColor の bit 数)の直前に掛ける。模様はフレーム番号から。
			OutputDitherSettings dither{};
			dither.enabled = GCVarOutputDither.Get() != 0;
			dither.animate = GCVarOutputDitherAnimate.Get();
			dither.frameIndex = ctx.view.FrameIndex();
			ctx.Write<FinalColorProduct>(_tonemapPass->AddPass(graph, sceneColor, width, height, exposure.autoState, exposure.manualExposure,
				ctx.view.Settings().screenFade, localExposure, look, LdrOutputFormat(display), dither));
			return;
		}
		// HDR 表示(HdrOutput.md §3): シーン = 表示リニア(HdrOutputColor)、FinalColor = その上に重ねる SDR の層(透明でクリア)。
		ctx.Write<HdrOutputColorProduct>(_tonemapPass->AddPassHdr(graph, sceneColor, width, height, exposure.autoState,
			exposure.manualExposure, ctx.view.Settings().screenFade, display.peakNits, localExposure, look));
		ctx.Write<FinalColorProduct>(TonemapPass::AddTransparentOverlayLayer(graph, width, height));
	}
}
