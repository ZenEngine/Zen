#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/** トーンマップの設定。exposure はトーンマップ前に乗じる露出(将来は自動露出が毎フレーム書く)。 */
	struct TonemapSettings final
	{
		// マニュアル露出(自動露出 OFF 時のみ使用。既定は自動=ON)。物理単位化に伴い旧「基準 10」の
		// チューニングは撤廃。ライトのプリ露出(RenderSceneBinder)で晴天日中がほぼ中間グレーに載るため既定 1.0。
		// 本経路は自動露出([[AutoExposurePass]])で、これはあくまでフォールバック(シーン毎に調整前提)。
		float exposure{ 1.0f };
	};

	/**
	* HDR シーンカラー(RGBA16F)を LDR(B8G8R8A8)へ変換するフルスクリーンパス。
	* 演算子は r.Tonemap で選択(2=ACES 2.0 既定・1=GT フォールバック)+ sRGB OETF。
	* ACES 変換は AcesTonemap.slang の純関数(フル ACES 2.0 出力変換。パラメータ/色相表は
	* Aces2OutputTransform が生成し、生成時に一度だけ raw バッファへ置く。将来は 3D LUT へベイクし
	* LUT サンプルへ置換予定)。
	*/
	class ZNRENDERER_API TonemapPass final
	{
	public:
		TonemapPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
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
		/** 設定を呼び出しごとに渡す版(パスの可変状態を触らない = view ごとに違う露出を並列に積める)。 */
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RGBufferHandle autoExposureState, const TonemapSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _pipeline{};
		rhi::BufferHandle _acesParams{}; // ACES 2.0 パラメータ + 色相表(不変。Upload 常駐・raw SRV)
		TonemapSettings _settings{};
	};
}
