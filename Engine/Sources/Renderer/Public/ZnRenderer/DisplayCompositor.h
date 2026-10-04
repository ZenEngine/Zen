#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/DisplayOutput.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnCore/Math/Color.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* HDR 表示の窓の合成と符号化(Docs/Design/HdrOutput.md §6)。UiRenderer が窓ごとに使う。
	*
	* 流れ(HDR 表示の窓):
	*   1. AddComposeTarget: 窓の合成先(R16G16B16A16_Float・表示リニア 1.0 = 100 nits)を背景色でクリア
	*   2. AddViewportComposite: viewport ごとに HDR シーン + その上の SDR の層を矩形へ書く
	*   3. AddUiLayer: GameUi / ImGui を描く SDR の層(B8G8R8A8・(0,0,0,0) でクリア)。描画は既存の PSO のまま
	*   4. AddEncode: 合成先 + UI の層 → バックバッファ(scRGB / HDR10)
	* 撮影(viewport capture・スクリーンショット)は AddSdrResolve で SDR の 8bit にしてから読み戻す。
	* SDR 表示の窓はこのクラスを使わない(従来どおり B8G8R8A8 のバックバッファへ直接)。
	*/
	class ZNRENDERER_API DisplayCompositor final
	{
	public:
		DisplayCompositor(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~DisplayCompositor() = default;

		DisplayCompositor(const DisplayCompositor&) = delete;
		DisplayCompositor& operator=(const DisplayCompositor&) = delete;

		/** 窓の合成先を作り、背景色(sRGB の SDR 色。紙白の明るさで載せる)でクリアして返す。 */
		[[nodiscard]] static RGTextureHandle AddComposeTarget(RenderGraph& graph, uint32_t width, uint32_t height,
			const LinearColor& clearColorSrgb, float paperWhiteNits);

		/** GameUi / ImGui を描く層(B8G8R8A8・(0,0,0,0) でクリア)。premultiplied α で積まれる前提。 */
		[[nodiscard]] static RGTextureHandle AddUiLayer(RenderGraph& graph, uint32_t width, uint32_t height);

		/**
		* viewport の出力を合成先の矩形 (x, y, width, height) へ書き、合成先の新しい版を返す。
		* hdrColor が無効なら sdrColor を不透明の SDR 画像として紙白の明るさで載せる(置き換え表示など)。
		*/
		[[nodiscard]] RGTextureHandle AddViewportComposite(RenderGraph& graph, RGTextureHandle composeTarget,
			RGTextureHandle hdrColor, RGTextureHandle sdrColor, int32_t x, int32_t y, uint32_t width, uint32_t height,
			float paperWhiteNits) const;

		/**
		* 合成先(+ UI の層。無効なら無し)をバックバッファへ符号化して返す。mode は HdrScRgb / Hdr10
		* (バックバッファの形式はそれぞれ R16G16B16A16_Float / R10G10B10A2_Unorm であること)。
		*/
		[[nodiscard]] RGTextureHandle AddEncode(RenderGraph& graph, RGTextureHandle composeTarget, RGTextureHandle uiLayer,
			RGTextureHandle backBuffer, DisplayOutputMode mode, float paperWhiteNits) const;

		/**
		* 撮影用の SDR 画像(B8G8R8A8・sRGB)を作る。hdrColor(表示リニア)は紙白を 1.0 にして飽和させ、sdrColor が
		* あればその上に重ねる(sdrIsOverlay = true なら premultiplied α の層、false なら不透明の画像)。
		*/
		[[nodiscard]] RGTextureHandle AddSdrResolve(RenderGraph& graph, RGTextureHandle hdrColor, RGTextureHandle sdrColor,
			uint32_t width, uint32_t height, float paperWhiteNits, bool sdrIsOverlay = true) const;

		/** 紙白 nits → 表示リニアの倍率(1.0 = 100 nits)。1 nit 未満は 1 nit とみなす。 */
		[[nodiscard]] static float PaperWhiteScale(float paperWhiteNits) noexcept;

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _compositeHdrPipeline{};
		rhi::PipelineHandle _encodeScRgbPipeline{};
		rhi::PipelineHandle _encodeHdr10Pipeline{};
		rhi::PipelineHandle _sdrResolvePipeline{};
	};
}
