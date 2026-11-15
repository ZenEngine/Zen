#pragma once

#include <ZnRenderer/ViewState.h>
#include <ZnRenderer/Pipeline/RenderFrame.h>
#include <ZnRenderer/Pipeline/RenderPipelineDesc.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include "../../Common/HzbPass.h"
#include <cstdint>
#include <memory>

namespace zen
{

	/**
	* 水面 forward(BeforeTransparents+10。Ocean.md): 不透明シーンのコピー(屈折背景)→ 深度 + velocity MRT へ
	* CSM/雲影/クラスタライト付きで描く。半透明の前。
	*/
	class WaterRenderer final
	{
	public:
		explicit WaterRenderer(const RenderPipelineBuildContext& context);
		~WaterRenderer();

		/** 海洋 feature の per-frame 入力(forward 入力・LOD・FFT シミュレーション)。feature の収集より前に要る。 */
		void PrepareView(RenderFrame& ctx, const FrameFogVolume& fogVolume);
		/** 水面 forward を FrameSceneColor::color へ(velocity を書き足す)。skyLuts = 大気減光用(SkyRenderer::AddPasses の戻り値)。 */
		void AddPasses(RenderFrame& ctx, const FrameSkyLuts& skyLuts);

	private:
		/** 海洋 forward の永続コピー(view の状態が持つ)の確保 / リサイズ。 */
		void EnsureOceanSceneCopy(ViewState::OceanSceneCopyState& copy, uint32_t width, uint32_t height) const;

	private:
		rhi::Device& _device;
		HzbPass _hzb; // 水面 SSR の Hi-Z(不透明深度の Max 縮小。transient。SsrPass と同じ生成)
		// 海洋 forward(M2)の不透明シーンコピー(屈折の背景)を作る CS。コピー先の永続テクスチャは view の状態
		// (ViewState::oceanSceneCopy)が持つ = このクラスはフレームをまたぐ状態を持たない。
		rhi::PipelineHandle _oceanSceneCopyPipeline{};
	};
}
