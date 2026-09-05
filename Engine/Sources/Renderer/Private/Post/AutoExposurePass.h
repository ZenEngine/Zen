#pragma once
#include <ZnRenderCore/RenderGraph/RenderGraphHandle.h>
#include <ZnRenderer/RenderViewState.h> // AutoExposureState(適応状態は view 状態が所有)
#include <ZnRhi/RhiFwd.h>
#include <ZnRhi/RhiTypes.h>

namespace zen
{
	class RenderGraph;
	class PsoCache;
	class ShaderLibrary;

	/**
	* 自動露出の設定。定式化は Frostbite(Lagarde & de Rousiers 2014)の EV100:
	*   EV100 = log2(avgLum * 100 / 12.5),  exposure = 1 / (1.2 * 2^EV100)
	*
	* **単位は物理値**(輝度 = cd/m²・EV100 = 実世界の露出値)。シーンカラーはプリ露出
	* (kLightPreExposure)済みのため、シェーダへは FillConstants が log2(kLightPreExposure) ≈ -16 の
	* シフトで計測空間へ変換して渡す — ここの値を物理の直感(晴天=EV15 等)のまま書けるようにする。
	*/
	struct AutoExposureSettings final
	{
		/** 計測レンジの下端(物理 log2 輝度)。これ未満は黒として計測から除外。-14 ≈ 星明かりの地面。 */
		float minLogLuminance{ -14.0f };

		/** 計測レンジの幅(EV)。[-14, +18] = 輝度 2^-14 〜 26 万 cd/m²(晴天スペキュラ余裕込み)。 */
		float logLuminanceRange{ 32.0f };

		/** 明所への適応速度(大きいほど速い)。人間の目は明順応の方が速い。 */
		float speedUp{ 3.0f };

		/** 暗所への適応速度。 */
		float speedDown{ 1.0f };

		/** 露出補正(EV。+で明るく写す)。 */
		float exposureCompensation{ 0.0f };

		/**
		* この割合より暗い画素を計測から捨てる。CSM 導入後のシーンは「大面積の影+直射日光のパッチ」の
		* 二峰性になるため、高くしすぎる(旧 0.6)と日光パッチだけに露出が合い画面が沈む。
		*/
		float lowPercentile{ 0.45f };

		/** この割合より明るい画素を捨てる(太陽ディスク・直射ハイライト等の外れ値対策)。 */
		float highPercentile{ 0.95f };

		/** 適応する EV100 の範囲(物理 EV100・演出上の下限/上限。-6=星明かり 〜 18=快晴の雪原)。 */
		float minEv100{ -6.0f };
		float maxEv100{ 18.0f };
	};

	/**
	* 自動露出(ヒストグラム方式)。HDR シーンカラーから log2 輝度ヒストグラム(64 ビン)を集計し、
	* パーセンタイル刈り込み → 平均輝度 → 目標 EV100 → 時間適応、の結果を GPU 常駐の露出バッファ
	* ({ exposure, ev100, magic } = 12B raw)へ書く。CPU リードバックはしない
	* (Tonemap が同フレーム内で SRV として読む。バリアは RenderGraph が引く)。
	* 無効時はパス自体を積まない(Tonemap はマニュアル露出へフォールバック)。
	*/
	class AutoExposurePass final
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
		*/
		[[nodiscard]] RGBufferHandle AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RenderViewState::AutoExposureState& viewState);
		/** 設定を呼び出しごとに渡す版(パスの可変状態を触らない)。 */
		[[nodiscard]] RGBufferHandle AddPasses(RenderGraph& graph, RGTextureHandle sceneColorHdr,
			uint32_t width, uint32_t height, RenderViewState::AutoExposureState& viewState, const AutoExposureSettings& settings);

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
