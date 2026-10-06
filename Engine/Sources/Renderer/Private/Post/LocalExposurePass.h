#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** ローカル露出のグリッド生成の入力。 */
	struct LocalExposureGridInputs final
	{
		RGTextureHandle sceneColor{};    // 局所補正前の HDR(測光と同じ色)
		RGBufferHandle exposureState{};  // 自動露出の状態バッファ(無効 = manualExposure を使う)
		float manualExposure{ 1.0f };    // 状態バッファが無効 / 未初期化のときの表示露出
		float middleGray{ 0.18f };       // ExposureParams::middleGray
		float compensationEV{ 0.0f };    // ExposureParams::compensationEV(ピボットから除く)
	};

	/** 生成したグリッド(同じグラフの中でだけ有効)。 */
	struct LocalExposureGrid final
	{
		RGBufferHandle grid{};   // 平滑化後(float。形式 = LocalExposureMath.h)
		RGBufferHandle accum{};  // 集計(uint。検証用に公開)
		uint32_t gridWidth{ 0 };
		uint32_t gridHeight{ 0 };
	};

	/**
	* ローカル露出のグリッド生成(設計: Docs/Design/LocalExposureImplementationPlan.md D3)。
	* シーンカラーのピボット相対 log 輝度を「画面タイル × 輝度ビン」へ整数で集計し、3 軸を平滑化する。
	* 一時バッファはすべてグラフ所有で、フレーム間の履歴は持たない。適用(slice)は読む側が行う。
	*/
	class ZNRENDERER_API LocalExposurePass final
	{
	public:
		LocalExposurePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);

		LocalExposurePass(const LocalExposurePass&) = delete;
		LocalExposurePass& operator=(const LocalExposurePass&) = delete;

		/** クリア → 集計 → 平滑化(X / Y / 輝度)を graph へ積む。寸法は sceneColor の desc から取る。 */
		[[nodiscard]] LocalExposureGrid AddPasses(RenderGraph& graph, const LocalExposureGridInputs& inputs);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _clearPipeline{};
		rhi::PipelineHandle _splatPipeline{};
		rhi::PipelineHandle _filterPipeline{};
	};
}
