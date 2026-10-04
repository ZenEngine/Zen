#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/PostProcess/ExposureParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/ViewportHistory.h> // AutoExposureState(適応状態は view 状態が所有)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 自動露出(ヒストグラム方式)。HDR シーンカラーから log2 輝度ヒストグラム(64 ビン)を集計し、
	* パーセンタイル刈り込み → 平均輝度 → 目標 EV100 → 時間適応、の結果を GPU 常駐の露出バッファ
	* ({ exposure, ev100, magic } = 12B raw)へ書く。CPU リードバックはしない
	* (Tonemap が同フレーム内で SRV として読む。バリアは RenderGraph が引く)。
	* 無効時はパス自体を積まない(Tonemap はマニュアル露出へフォールバック)。
	*/
	class ZNRENDERER_API AutoExposurePass final
	{
	public:
		AutoExposurePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~AutoExposurePass();

		AutoExposurePass(const AutoExposurePass&) = delete;
		AutoExposurePass& operator=(const AutoExposurePass&) = delete;

		/**
		* ヒストグラム集計 + 縮約/適応の CS 2 本を graph へ積み、露出状態バッファ(import 済み)の
		* ハンドルを返す。Tonemap はこれを Read 宣言して読む(= 依存とバリアが自動で繋がる)。
		*
		* **測光寸法は sceneColorHdr の desc から取る**(呼び手は渡さない)。呼び手が別途持っている
		* 寸法を渡す設計だと、アップスケール時に「テクスチャは出力解像度・寸法は内部解像度」の
		* 食い違いが起きて画面の一部しか測らない(2026-09 に実際に起きた)。
		*
		* 設定は呼び出しごとに受け取る(パスは設定を持たない)。
		*/
		[[nodiscard]] RGBufferHandle AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			ViewportHistory::AutoExposureState& viewState, const ExposureParams& settings, double timeSeconds);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _histogramPipeline{};
		rhi::PipelineHandle _reducePipeline{};

		// ヒストグラム(uint × 64。縮約 CS が読み取り後にゼロクリア=フレームを跨ぐ意味を持たないスクラッチ)。
		// 露出状態バッファと適応タイマは view 状態(ViewportHistory::AutoExposureState)が所有する。
		rhi::BufferHandle _histogram{};

	};
}
