#pragma once
#include <ZnRenderer/Pipeline/RenderFrame.h> // FrameBloom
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
	* HDR シーンカラー(TAA 後)から半解像度ピラミッドを作る。合成はここではしない: トーンマップのパスがシーンを読むときに
	* lerp(scene, bloom, strength) で混ぜる(TonemapPass の bloom 引数。専用の合成パスとフル解像度の HDR 1 枚を持たない)。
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

		/**
		* ピラミッド(ダウン → アップ)を積み、合成の入力(最上段 = 半解像度を持つチェーンと強さ)を返す。
		* 画面が小さすぎて積まなかったときは無効(FrameBloom::IsValid() == false)。
		* 設定は呼び出しごとに受け取る(パスは設定を持たない = view ごとに違う値を並列に積める)。
		*/
		[[nodiscard]] FrameBloom AddPasses(RenderGraph& graph, RGTextureHandle sceneColor, const RenderView& view,
			const BloomParams& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _downsamplePipeline{};
		rhi::PipelineHandle _upsamplePipeline{};
	};
}
