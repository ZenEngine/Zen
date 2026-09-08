#pragma once
#include <ZnRenderer/RendererApi.h>
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/RenderViewState.h> // AutoExposureState(適応状態は view 状態が所有)
#include <ZnRenderer/LightUnits.h> // kMiddleGray(露出基準の唯一の定義)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 自動露出の設定。EV100 は Frostbite(Lagarde & de Rousiers 2014)と同じ定義:
	*   EV100 = log2(avgLum * 100 / 12.5)
	* 露出への変換は middleGray 基準(ExposureFromEv100)で、写真式の 1/(1.2·2^EV100) は使わない。
	*
	* **単位は物理値**(輝度 = cd/m²・EV100 = 実世界の露出値)。シーンカラーはプリ露出
	* (kLightPreExposure)済みのため、シェーダへは FillConstants が log2(kLightPreExposure) ≈ -16 の
	* シフトで計測空間へ変換して渡す — ここの値を物理の直感(晴天=EV15 等)のまま書けるようにする。
	*/
	struct AutoExposureSettings final
	{
		/**
		* 計測レンジの下端(物理 log2 輝度)。これ未満はレンジ下端へクランプして計測する。
		*
		* 値は**固定プリ露出 + RGBA16F の実効下限**で決まる。半精度の非正規化数は k·2^-24 なので
		* 相対精度 10% を保つには計測空間で 5.96e-7 以上が要り、kLightPreExposure = 1.5e-5 で割ると
		* 物理 0.040 cd/m² ≈ log2 -4.65。これより暗い値はシーンカラーへ保存する時点で潰れ、
		* 異なる輝度が同じ値になるので、ヒストグラム側で受けても情報は戻らない。
		* -5 ≈ 0.031 cd/m² ≈ 月明かりの地面。**ここを下げられるのは per-view 動的プリ露出を
		* 入れたときだけ**で、設定値だけ下げても嘘になる(旧既定 -14 がその状態だった)。
		*/
		float minLogLuminance{ -5.0f };

		/** 計測レンジの幅(EV)。[-5, +18] = 実効下限 〜 26 万 cd/m²(晴天スペキュラ余裕込み)。 */
		float logLuminanceRange{ 23.0f };

		/** 明所への適応速度(大きいほど速い)。人間の目は明順応の方が速い。 */
		float speedUp{ 3.0f };

		/** 暗所への適応速度。 */
		float speedDown{ 1.0f };

		/** 露出補正(EV。+で明るく写す)。 */
		float exposureCompensation{ 0.0f };

		/**
		* 計測に使う画素の範囲(累積比率)。既定は中央値をまたいで**対称**に取る —
		* [0.1, 0.9] の中心は 50 パーセンタイルで、系統的な偏りのない刈り込み平均になる。
		*
		* 対称が消すのは偏りだけで、二峰性の分布や構図変化による露出の揺れは残る。
		* 明部を優先する非対称な測光も設計としては有効(見せたい対象が明部にあるゲーム)。
		* ただし旧既定 [0.45, 0.95] はそれを意図したものではなく、0.6 から症状を追って下げた結果で、
		* 帯の中心が約 70 パーセンタイルにあった(明暗半々の画で 2.3 EV 明るく読む)。
		* 既定は原則的な対称に戻し、非対称は意図して選ぶ(2026-09)。
		*/
		float lowPercentile{ 0.1f };

		/** 上側の切り捨て(太陽ディスク・直射ハイライト等の外れ値対策)。lowPercentile と対称に保つ。 */
		float highPercentile{ 0.9f };

		/** 適応する EV100 の範囲(物理 EV100・演出上の下限/上限。-6=星明かり 〜 18=快晴の雪原)。 */
		float minEv100{ -6.0f };
		float maxEv100{ 18.0f };

		/** 測光輝度を写す先(トーンマップ前・線形)。既定 = kMiddleGray(0.18)。 */
		float middleGray{ kMiddleGray };
	};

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

		[[nodiscard]] AutoExposureSettings& Settings() noexcept { return _settings; }
		[[nodiscard]] const AutoExposureSettings& Settings() const noexcept { return _settings; }

		/**
		* ヒストグラム集計 + 縮約/適応の CS 2 本を graph へ積み、露出状態バッファ(import 済み)の
		* ハンドルを返す。Tonemap はこれを Read 宣言して読む(= 依存とバリアが自動で繋がる)。
		*
		* **測光寸法は sceneColorHdr の desc から取る**(呼び手は渡さない)。呼び手が別途持っている
		* 寸法を渡す設計だと、アップスケール時に「テクスチャは出力解像度・寸法は内部解像度」の
		* 食い違いが起きて画面の一部しか測らない(2026-09 に実際に起きた)。
		*/
		[[nodiscard]] RGBufferHandle AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			RenderViewState::AutoExposureState& viewState);
		/** 設定を呼び出しごとに渡す版(パスの可変状態を触らない)。 */
		[[nodiscard]] RGBufferHandle AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			RenderViewState::AutoExposureState& viewState, const AutoExposureSettings& settings);

	private:
		rhi::Device& _device;
		rhi::PipelineHandle _histogramPipeline{};
		rhi::PipelineHandle _reducePipeline{};

		// ヒストグラム(uint × 64。縮約 CS が読み取り後にゼロクリア=フレームを跨ぐ意味を持たないスクラッチ)。
		// 露出状態バッファと適応タイマは view 状態(RenderViewState::AutoExposureState)が所有する。
		rhi::BufferHandle _histogram{};

		AutoExposureSettings _settings{};
	};
}
