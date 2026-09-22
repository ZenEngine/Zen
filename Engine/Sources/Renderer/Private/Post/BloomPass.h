#pragma once
#include <ZnRenderer/PostProcess/BloomParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;

	/**
	* Bloom(Jimenez 2014 系: 13 タップダウンサンプル + テントアップサンプル + しきい値なし合成)。
	* HDR シーンカラー(TAA 後)から半解像度ピラミッドを作り、合成後のシーンカラーを返す。
	* ピラミッドの各段はミップ毎に独立した transient テクスチャ(RenderGraph の
	* whole-resource バリア追跡と整合させるため。同一テクスチャの mip 間 read/write を避ける)。
	*/
	class BloomPass final
	{
	public:
		BloomPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~BloomPass();

		BloomPass(const BloomPass&) = delete;
		BloomPass& operator=(const BloomPass&) = delete;

		/** ピラミッドの結果(合成の入力)。invalid = ピラミッドを積まなかった(画面が小さすぎる)。 */
		struct Pyramid final
		{
			RGTextureHandle texture{}; // 最上段(半解像度)を持つチェーン(up または down)
			bool valid{ false };
		};

		/**
		* ピラミッド(ダウン→アップ)だけを積む。入力の HDR から半解像度の bloom を作る = 合成とは別に積める
		* (async compute で DOF/モーションブラーと重ねる用。入力は DOF 前の HDR でよい: Jimenez 2014 の
		* しきい値なし低強度合成では、ボケ前/後の輝点の差は合成結果でほぼ見えない)。
		*/
		[[nodiscard]] Pyramid AddPyramidPasses(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
			const BloomParams& settings);

		/** 合成だけを積む: scene と bloom 最上段を低強度で混合した新しいシーンカラーを返す(pyramid が invalid なら scene をそのまま返す)。 */
		[[nodiscard]] RGTextureHandle AddCompositePass(RenderGraph& graph, RGTextureHandle sceneColor, const Pyramid& pyramid,
			const RenderView& view, const BloomParams& settings);

		/**
		* ピラミッド+合成を積み、bloom 合成済みのシーンカラー(新規テクスチャ)を返す(= AddPyramidPasses → AddCompositePass)。
		* 設定は呼び出しごとに受け取る(パスは設定を持たない = view ごとに違う値を並列に積める)。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
			const BloomParams& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _downsamplePipeline{};
		rhi::PipelineHandle _upsamplePipeline{};
		rhi::PipelineHandle _compositePipeline{};
	};
}
