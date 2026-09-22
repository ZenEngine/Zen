#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/PostProcess/DepthOfFieldParams.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>
#include <cstdint>

namespace zen
{
	class RenderGraph;
	class RenderView;
	class PsoCache;
	class ShaderLibrary;
	class HistoryTexture;

	/** DOF の入力(Docs/Design/PostProcessDofMotionBlur.md)。 */
	struct DepthOfFieldInputs final
	{
		RGTextureHandle sceneColor{}; // TAA 後の HDR(全解像度 RGBA16F)
		RGTextureHandle sceneDepth{}; // reverse-Z
		/**
		* **薄い物体レイヤー**(任意。RG16F = (被覆率, reverse-Z 深度))。髪などの被覆合成される薄い物体が
		* 自分の深度を別に持つための契約。無効なら深度バッファのみ。被覆率で CoC を自分の深度の値へ寄せる。
		*/
		RGTextureHandle thinLayer{};
		/** velocity(RG16F UV 差。任意)。テンポラル蓄積の再投影に使う(無効 = カメラ再投影のみ)。 */
		RGTextureHandle velocity{};
		/** far/near 層の履歴(任意。両方 non-null でテンポラル蓄積が有効)。RenderViewState が所有。 */
		HistoryTexture* farHistory{ nullptr };
		HistoryTexture* nearHistory{ nullptr };
	};

	/**
	* 被写界深度(DepthOfField.slang)。物理カメラ(焦点距離 / F 値 / センサー幅 / 合焦距離)から符号付き CoC を出し、
	* 半解像度で near/far の 2 層を scatter-as-gather(3 リング 48 タップ + タイル膨張。絞り多角形 + 口径食)で
	* 集め、輝点は残差スプライトとして間接 draw で散布、far/near 層をテンポラル蓄積し、全解像度で合成する
	* (|CoC| 小の領域は全解像度の小 gather で再結合)。
	* 参照: Jimenez 2014(SIGGRAPH Advances)/ Abadie 2018 "A Life of a Bokeh"。
	*/
	class ZNRENDERER_API DepthOfFieldPass final
	{
	public:
		DepthOfFieldPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DepthOfFieldPass();

		DepthOfFieldPass(const DepthOfFieldPass&) = delete;
		DepthOfFieldPass& operator=(const DepthOfFieldPass&) = delete;

		/** パス群を積み、DOF 合成済みのシーンカラー(新規テクスチャ)を返す。debugView = CoC 可視化。 */
		[[nodiscard]] RGTextureHandle AddPasses(RenderGraph& graph, const DepthOfFieldInputs& inputs,
			const DepthOfFieldParams& settings, const RenderView& view, bool debugView);

		/**
		* CoC スケール(全解像度 px)。CoC(px) = scale · (d − S) / d。
		* 薄レンズ: 直径 A = f/N、CoC(mm) = A · f · |d − S| / (d · (S − f))、px = mm / sensorWidth · width。
		*/
		[[nodiscard]] static float ComputeCocScalePixels(const DepthOfFieldParams& settings, uint32_t width) noexcept;

		static constexpr uint32_t kMaxSprites{ 16384 }; // 輝点スプライトの上限(32B/個 = 512KB)

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _scatterClearPipeline{};
		rhi::PipelineHandle _setupPipeline{};
		rhi::PipelineHandle _tileMaxPipeline{};
		rhi::PipelineHandle _tileDilatePipeline{};
		rhi::PipelineHandle _gatherPipeline{};
		rhi::PipelineHandle _scatterPipeline{};   // 輝点スプライト(raster・加算)
		rhi::PipelineHandle _temporalPipeline{};
		rhi::PipelineHandle _compositePipeline{};
	};
}
