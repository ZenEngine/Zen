#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderer/Pipeline/LdrOutput.h>
#include <ZnRenderer/Pipeline/RenderFrame.h> // FrameLocalExposure / FrameBloom
#include <ZnRenderer/PostProcess/ChromaticAberrationParams.h>
#include <ZnRenderer/PostProcess/ColorGradingParams.h>
#include <ZnRenderer/PostProcess/TonemapParams.h>
#include <ZnRenderer/PostProcess/VignetteParams.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* トーンマップの見た目の設定: 演算子の選択と、直前に掛ける色の調整(Docs/Design/ColorGrading.md)。
	* 既定値 = ACES 2.0 で、色の調整は何もしない(シーンも従来どおり 1:1 で読む)。
	*/
	struct TonemapLook final
	{
		TonemapParams tonemap{};
		ColorGradingParams grading{};
		VignetteParams vignette{};
		ChromaticAberrationParams chromaticAberration{};
	};

	/**
	* 出力のディザ(SDR の FinalColor へ丸める直前。Docs/Design/HdrOutput.md §12)。既定値 = 掛けない(直接呼ぶテストは従来どおりの値)。
	* 1 段の幅は描く先の形式から決まる(8 bit = 1/255 / 10 bit = 1/1023)。模様のずらしは frameIndex だけから決める(animate = false なら固定)。
	*/
	struct OutputDitherSettings final
	{
		bool enabled{ false };
		bool animate{ true };
		uint64_t frameIndex{ 0 };
	};

	/**
	* HDR シーンカラー(RGBA16F)を表示用へ変換するフルスクリーンパス。SDR 表示は LDR(B8G8R8A8・sRGB)= AddPass、
	* HDR 表示は表示リニア(RGBA16F・1.0 = 100 nits・Rec.709)= AddPassHdr(Docs/Design/HdrOutput.md §4)。
	* 演算子は TonemapLook::tonemap(ポストプロセスの設定。既定 ACES 2.0)。CVar r.Tonemap が 0 以外なら、その演算子を強制する(開発用)。
	* ACES 変換は AcesTonemap.slang の純関数(フル ACES 2.0 出力変換。パラメータ/色相表は
	* Aces2OutputTransform が生成し、生成時に一度だけ raw バッファへ置く。将来は 3D LUT へベイクし
	* LUT サンプルへ置換予定)。
	*/
	class ZNRENDERER_API TonemapPass final
	{
	public:
		/**
		* 焼いた 3D LUT(永続。SDR / HDR で別。HdrOutput.md §13)。key = 焼きに効く定数(演算子・UCS・ピーク・ACES の表・一辺)のハッシュ。
		* 一致するフレームは焼かずに読むだけ(設定が変わったときだけ焼く)。実装の詳細だが、記録の関数(TonemapPass.cpp の無名名前空間)が触るので公開。
		*/
		struct LutCache final
		{
			rhi::TextureHandle texture{};
			uint32_t size{ 0 };
			uint64_t key{ 0 };
			bool baked{ false };
		};

		TonemapPass(rhi::Device& device, ShaderLibrary& shaders, PsoCache& psoCache);
		~TonemapPass();

		TonemapPass(const TonemapPass&) = delete;
		TonemapPass& operator=(const TonemapPass&) = delete;

		/**
		* トーンマップパスを graph へ積み、LDR 出力(`ldrFormat` = B8G8R8A8 か R10G10B10A2。LdrOutputFormat)のハンドルを返す。
		* `autoExposureState` が有効なら露出はそのバッファ(AutoExposurePass が書く GPU 常駐値)から読み、
		* 無効なら `manualExposure`(AddExposure が ExposureParams から解決した線形露出)を使う。
		* トーンマッパーは露出の設定を持たない(露出は ExposureParams の 1 グループ。UE / O3DE / HDRP と同じ)。
		* 値は呼び出しごとに受け取る(パスは設定を持たない = view ごとに違う露出を並列に積める)。
		* `localExposure` が有効(grid あり)なら、画素ごとの EV 補正を全体露出へ掛ける(LocalExposure ノードの成果)。
		* null / 無効なら従来どおりで、追加の読みもしない。
		* `bloom` が有効なら、シーンを読んだ直後(露出・グレードの前)に Bloom を lerp(scene, bloom, strength) で混ぜる
		* (BloomPass の成果。色収差が有効ならシーンと同じ点から読む)。無効なら混ぜず、追加の読みもしない。
		*/
		[[nodiscard]] RGTextureHandle AddPass(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RGBufferHandle autoExposureState, float manualExposure, float screenFade = 0.0f,
			const FrameLocalExposure* localExposure = nullptr, const TonemapLook& look = {},
			rhi::TextureFormat ldrFormat = rhi::TextureFormat::B8G8R8A8_Unorm, const OutputDitherSettings& dither = {},
			const FrameBloom& bloom = {});

		/**
		* HDR 表示用: 表示リニア(R16G16B16A16_Float・1.0 = 100 nits・Rec.709)を返す。peakNits = 表示のピーク
		* (トーンマップの到達点)。ACES のパラメータはピークごとに生成する(数 ms。ピークが変わったときだけ。
		* プロセス内でピーク別に共有)。露出・画面フェード・Bloom の扱いは AddPass と同じ。
		*/
		[[nodiscard]] RGTextureHandle AddPassHdr(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RGBufferHandle autoExposureState, float manualExposure, float screenFade, float peakNits,
			const FrameLocalExposure* localExposure = nullptr, const TonemapLook& look = {}, const FrameBloom& bloom = {});

		/**
		* HDR 表示での FinalColor(シーンの上に重ねる SDR の層)を作る: B8G8R8A8 を (0,0,0,0) でクリアして返す。
		* オーバーレイは One/InvSrcAlpha で積むので premultiplied α の層になる(RenderPipelineProducts.h の FinalColor)。
		*/
		[[nodiscard]] static RGTextureHandle AddTransparentOverlayLayer(RenderGraph& graph, uint32_t width, uint32_t height);

	private:
		rhi::Device& _device;
		LdrPipelines _pipeline{}; // SDR(FinalColor の 8 / 10 bit の 2 版)
		rhi::PipelineHandle _hdrPipeline{};
		rhi::PipelineHandle _lutBakePipeline{}; // 3D LUT を焼く CS(r.Tonemap.Lut > 0 のときだけ使う。HdrOutput.md §13)
		LutCache _lutSdr{};
		LutCache _lutHdr{};
		rhi::BufferHandle _acesParams{}; // ACES 2.0 パラメータ + 色相表(SDR 100 nits。不変。Upload 常駐・raw SRV)
		rhi::BufferHandle _blueNoise{};  // 出力のディザの模様(64×64 バイト = BlueNoise64.inl。不変。Upload 常駐・raw SRV)
		rhi::BufferHandle _acesHdrParams{}; // 同 HDR(_acesHdrPeakNits 用。ピークが変わったら作り直す)
		float _acesHdrPeakNits{ 0.0f };
	};
}
