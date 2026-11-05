#include "LocalExposureNode.h"
#include "../PipelineCommon.h"

#include "../../Post/LocalExposurePass.h"
#include <ZnRenderer/PostProcess/PostProcessView.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderer/PostProcess/LocalExposureParams.h>

#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/RenderViewSettings.h>
#include <ZnRenderCore/RenderGraph/RenderGraph.h>

namespace zen
{
	void LocalExposureNode::Describe(RenderPipelineNodeDeclarationBuilder& builder)
	{
		// 入力は測光と同じ内部解像度の HDR(Bloom 合成前の PreBloomSceneColor。無ければ SceneColor)。
		// 露出(ピボット)は Exposure の成果 = 同じフレームの値を読む。
		builder.Phase(RenderPhase::AfterPostProcess, 75).Branches(RenderBranchMask::Main)
			.Requires<SceneColorProduct>().Optional<PreBloomSceneColorProduct>().Requires<ExposureProduct>().Produces<LocalExposureProduct>();
	}

	LocalExposureNode::LocalExposureNode(const RenderPipelineBuildContext& context)
	{
		_pass = std::make_unique<LocalExposurePass>(context.device, context.shaders, context.psoCache);
	}

	LocalExposureNode::~LocalExposureNode()
	{

	}

	void LocalExposureNode::BuildGraph(RenderFrame& ctx)
	{
		// 値は解決済み(r.LocalExposure も同期点で畳み込み済み = ApplyDevelopmentPostProcessOverrides)。範囲と有限値はここで保証する。
		const PostProcessSnapshot& postProcess{ PostProcessOf(ctx.view) };
		const LocalExposureParams params{ postProcess.Get<LocalExposureParams>().Sanitized() };
		if (!params.IsActive() || !ctx.view.Settings().IsShown(ShowFlags::PostProcessing) || GCVarGiShowProbes.Get() != 0)
		{
			return; // 成果を書かない = Tonemap は従来どおり(追加の読みもしない)
		}
		const ExposureParams& exposureParams{ postProcess.Get<ExposureParams>() };
		const ExposureProduct::Type& exposure{ ctx.Read<ExposureProduct>() };
		// 測光と同じ色(Bloom 合成前)からグリッドを作る。適用側(Tonemap)は Bloom 後の色を読むが、ガイドは log 輝度なので
		// 低強度のブルームの差は格子の補間に埋もれる。
		const RGTextureHandle preBloom{ OptionalProduct<PreBloomSceneColorProduct>(ctx) };
		const RGTextureHandle sceneColor{ preBloom.IsValid() ? preBloom : ctx.Read<SceneColorProduct>() };

		LocalExposureGridInputs inputs{};
		inputs.sceneColor = sceneColor;
		inputs.exposureState = exposure.autoState;
		inputs.manualExposure = exposure.manualExposure;
		inputs.middleGray = exposureParams.middleGray;
		inputs.compensationEV = exposureParams.compensationEV;
		const LocalExposureGrid grid{ _pass->AddPasses(ctx.graph, inputs) };

		const rhi::TextureDesc& sceneColorDesc{ ctx.graph.GetTextureDesc(sceneColor) };
		LocalExposureProduct::Type result{};
		result.grid = grid.grid;
		result.gridWidth = grid.gridWidth;
		result.gridHeight = grid.gridHeight;
		result.sourceWidth = sceneColorDesc.width;
		result.sourceHeight = sceneColorDesc.height;
		result.middleGray = exposureParams.middleGray;
		result.compensationEV = exposureParams.compensationEV;
		result.strength = params.strength;
		result.shadowContrast = params.shadowContrast;
		result.highlightContrast = params.highlightContrast;
		result.maxBrightenEV = params.maxBrightenEV;
		result.maxDarkenEV = params.maxDarkenEV;
		result.softMix = params.softMix;
		result.debugMode = static_cast<uint32_t>(GCVarLocalExposureDebugView.Get());
		ctx.Write<LocalExposureProduct>(result);
	}
}
