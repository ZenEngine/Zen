#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class ShaderLibrary;

	/** トーンマップの設定。exposure はトーンマップ前に乗じる露出(将来は自動露出が毎フレーム書く)。 */
	struct TonemapSettings final
	{
		/** 既定 10 = DirectionalLight 強度 1.0(太陽イルミナンス基準)が日中の見た目になる基準露出。 */
		float exposure{ 10.0f };
	};

	/**
	* HDR シーンカラー(RGBA16F)を LDR(B8G8R8A8)へ変換するフルスクリーンパス。
	* 演算子は r.Tonemap で選択(2=ACES 2.0 既定・1=GT フォールバック)+ sRGB OETF。
	* ACES 変換は AcesTonemap.slang の純関数(将来は 3D LUT へベイクし LUT サンプルへ置換予定)。
	*/
	class TonemapPass final
	{
	public:
		TonemapPass(rhi::Device& device, ShaderLibrary& shaders);
		~TonemapPass();

		TonemapPass(const TonemapPass&) = delete;
		TonemapPass& operator=(const TonemapPass&) = delete;

		[[nodiscard]] TonemapSettings& Settings() noexcept { return _settings; }
		[[nodiscard]] const TonemapSettings& Settings() const noexcept { return _settings; }

		/**
		* トーンマップパスを graph へ積み、LDR 出力(B8G8R8A8)のハンドルを返す。
		* `autoExposureState` が有効なら露出はそのバッファ(AutoExposurePass が書く GPU 常駐値)から読み、
		* 無効ならマニュアル露出(Settings().exposure)を使う。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RGBufferHandle autoExposureState = {});

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		TonemapSettings _settings{};
	};
}
