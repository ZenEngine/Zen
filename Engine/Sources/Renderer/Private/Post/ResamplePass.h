#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 解像度変換(内部解像度 → 出力解像度)のフルスクリーンリサンプル(ZnShaders/PostProcess/Resample.slang)。
	*  - AddColorPass: 色をバイリニアで出力サイズへ。アップスケーラ(FSR/XeSS 等のプラグイン)が無い構成で、
	*    r.RenderScale < 1 のときの**フォールバック**。アップスケーラがあるときは積まれない。
	*  - AddDepthPass: 深度(reverse-Z)をポイントで出力サイズの R32_FLOAT へ。出力解像度で動くオーバーレイ
	*    (グリッド/アイコン/デバッグ線)が Load(pixel) で深度テストするため、深度も出力サイズに揃える。
	* 内部 == 出力のときは呼び側が積まない(ハンドルをそのまま流す)。
	*/
	class ResamplePass final
	{
	public:
		ResamplePass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~ResamplePass();

		ResamplePass(const ResamplePass&) = delete;
		ResamplePass& operator=(const ResamplePass&) = delete;

		/** 色を出力サイズへ(バイリニア)。出力フォーマットは入力と同じ想定で format を渡す。 */
		[[nodiscard]] RGTextureHandle AddColorPass(RenderGraph& graph, RGTextureHandle source, rhi::TextureFormat format,
			uint32_t outputWidth, uint32_t outputHeight);
		/** 深度を出力サイズの R32_FLOAT へ(ポイント)。 */
		[[nodiscard]] RGTextureHandle AddDepthPass(RenderGraph& graph, RGTextureHandle sourceDepth,
			uint32_t outputWidth, uint32_t outputHeight);

	private:
		[[nodiscard]] rhi::PipelineHandle ColorPipeline(rhi::TextureFormat format);

		rhi::Device& _device;
		ShaderLibrary& _shaders;
		PsoCache& _psoCache;
		rhi::PipelineHandle _depthPipeline{};
		rhi::PipelineHandle _colorPipelines[4]{}; // フォーマット別(遅延生成)
		rhi::TextureFormat _colorFormats[4]{};
		uint32_t _colorPipelineCount{ 0 };
	};
}
