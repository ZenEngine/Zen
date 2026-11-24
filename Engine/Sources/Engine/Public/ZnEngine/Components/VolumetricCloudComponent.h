#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <cstdint>

namespace zen
{
	/**
	* ボリューメトリック雲(Nubis Evolved 2022 "Skies" 型)コンポーネント。1 ワールドに 1 つ置く想定
	* (複数あれば最後に同期されたものが勝つ)。**置かなければ雲は描かれない**(SkyAtmosphereComponent と同じ規約)。
	* 単位系(km/惑星半径)と太陽方向は SkyAtmosphere/DirectionalLight と共有し、ここでは持たない。
	*
	* プロパティは 2 群:
	* - 天候状態(coverage/type/高さ/cirrus/風/降水): NDF 生成器のリアルタイムパラメータ。変更は
	*   _weatherBlendSeconds かけて遷移する(ゲームプレイからの天候切替用。0 = 即時)。
	* - 見た目/品質(層高度・ノイズ・ライティング・マーチ予算・時間再構成・雲影): 即時反映。
	* 描画側は Renderer の VolumetricCloudsFeature(結線は RenderSceneBinder::SyncVolumetricClouds)。
	* 見た目の真実はこのコンポーネントだけ(`r.cloud.*` は品質/デバッグ用で見た目を上書きしない)。
	*/
	ZNCLASS(AddComponentMenu = "Rendering/Environment/Volumetric Cloud")
	class ZNENGINE_API VolumetricCloudComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		//--- 天候状態
		[[nodiscard]] float GetCoverageBias() const noexcept { return _coverageBias; }
		[[nodiscard]] float GetCoverageScale() const noexcept { return _coverageScale; }
		[[nodiscard]] float GetTypeBias() const noexcept { return _typeBias; }
		[[nodiscard]] float GetBottomTypeBias() const noexcept { return _bottomTypeBias; }
		[[nodiscard]] float GetMinHeight01() const noexcept { return _minHeight01; }
		[[nodiscard]] float GetMaxHeight01() const noexcept { return _maxHeight01; }
		[[nodiscard]] float GetHeightVariation() const noexcept { return _heightVariation; }
		[[nodiscard]] float GetCirrusCoverage() const noexcept { return _cirrusCoverage; }
		[[nodiscard]] float GetCirrusType() const noexcept { return _cirrusType; }
		[[nodiscard]] float GetEvolutionSpeed() const noexcept { return _evolutionSpeed; }
		[[nodiscard]] float GetWindSpeedMps() const noexcept { return _windSpeedMps; }
		[[nodiscard]] float GetWindDirectionDeg() const noexcept { return _windDirectionDeg; }
		[[nodiscard]] float GetPrecipitation() const noexcept { return _precipitation; }
		[[nodiscard]] float GetWeatherBlendSeconds() const noexcept { return _weatherBlendSeconds; }

		//--- 層
		[[nodiscard]] float GetLayerMinKm() const noexcept { return _layerMinKm; }
		[[nodiscard]] float GetLayerMaxKm() const noexcept { return _layerMaxKm; }
		[[nodiscard]] float GetCirrusAltitudeKm() const noexcept { return _cirrusAltitudeKm; }
		[[nodiscard]] float GetNdfExtentKm() const noexcept { return _ndfExtentKm; }
		[[nodiscard]] float GetCirrusScaleKm() const noexcept { return _cirrusScaleKm; }

		//--- ノイズ
		[[nodiscard]] float GetNoiseScale() const noexcept { return _noiseScale; }
		[[nodiscard]] float GetHhfDistanceKm() const noexcept { return _hhfDistanceKm; }
		[[nodiscard]] float GetMipDistanceScale() const noexcept { return _mipDistanceScale; }
		[[nodiscard]] float GetBillowyScale() const noexcept { return _billowyScale; }

		//--- ライティング
		[[nodiscard]] float GetExtinction() const noexcept { return _extinction; }
		[[nodiscard]] float GetPhaseForwardG() const noexcept { return _phaseForwardG; }
		[[nodiscard]] float GetPhaseBackwardG() const noexcept { return _phaseBackwardG; }
		[[nodiscard]] float GetPhaseLobeMix() const noexcept { return _phaseLobeMix; }
		[[nodiscard]] float GetMsDepthPower() const noexcept { return _msDepthPower; }
		[[nodiscard]] float GetMsHeightPower() const noexcept { return _msHeightPower; }
		[[nodiscard]] float GetLightEnergyScale() const noexcept { return _lightEnergyScale; }
		[[nodiscard]] float GetAmbientStrength() const noexcept { return _ambientStrength; }
		[[nodiscard]] float GetGroundAlbedo() const noexcept { return _groundAlbedo; }
		[[nodiscard]] float GetRainAbsorption() const noexcept { return _rainAbsorption; }
		[[nodiscard]] float GetAmbientOcclusionScale() const noexcept { return _ambientOcclusionScale; }
		[[nodiscard]] int32_t GetMsOctaves() const noexcept { return _msOctaves; }
		[[nodiscard]] float GetMsAttenuation() const noexcept { return _msAttenuation; }
		[[nodiscard]] float GetMsContribution() const noexcept { return _msContribution; }
		[[nodiscard]] float GetMsEccentricity() const noexcept { return _msEccentricity; }

		//--- マーチ
		[[nodiscard]] int32_t GetStepCountZenith() const noexcept { return _stepCountZenith; }
		[[nodiscard]] int32_t GetStepCountHorizon() const noexcept { return _stepCountHorizon; }
		[[nodiscard]] int32_t GetLightSampleCount() const noexcept { return _lightSampleCount; }
		[[nodiscard]] float GetLightMarchKm() const noexcept { return _lightMarchKm; }
		[[nodiscard]] float GetMaxMarchKm() const noexcept { return _maxMarchKm; }
		[[nodiscard]] float GetStepLodScale() const noexcept { return _stepLodScale; }

		//--- 時間再構成
		[[nodiscard]] float GetTemporalBlend() const noexcept { return _temporalBlend; }
		[[nodiscard]] float GetFarFilterStartKm() const noexcept { return _farFilterStartKm; }
		[[nodiscard]] float GetFarFilterRangeKm() const noexcept { return _farFilterRangeKm; }
		[[nodiscard]] float GetFarFilterStrength() const noexcept { return _farFilterStrength; }

		//--- 雲影
		[[nodiscard]] bool GetShadowEnabled() const noexcept { return _shadowEnabled; }
		[[nodiscard]] float GetShadowExtentKm() const noexcept { return _shadowExtentKm; }
		[[nodiscard]] int32_t GetShadowResolution() const noexcept { return _shadowResolution; }

		//--- ゲームプレイからの天候切替(MarkChanged で結線層が再同期する)。
		void SetCoverageBias(float value) noexcept { _coverageBias = value; MarkChanged(); }
		void SetCoverageScale(float value) noexcept { _coverageScale = value; MarkChanged(); }
		void SetTypeBias(float value) noexcept { _typeBias = value; MarkChanged(); }
		void SetBottomTypeBias(float value) noexcept { _bottomTypeBias = value; MarkChanged(); }
		void SetPrecipitation(float value) noexcept { _precipitation = value; MarkChanged(); }
		void SetWindSpeedMps(float value) noexcept { _windSpeedMps = value; MarkChanged(); }
		void SetWindDirectionDeg(float value) noexcept { _windDirectionDeg = value; MarkChanged(); }
		void SetWeatherBlendSeconds(float value) noexcept { _weatherBlendSeconds = value; MarkChanged(); }

	protected:
		// 既定値は Renderer 側(VolumetricCloudsSettings / CloudWeatherState)の既定と同一に保つこと。

		//==== 天候状態(NDF 生成器のリアルタイムパラメータ。2022 p70-78) ====

		/** 雲量のバイアス [-1,1]。+で雲の数と大きさが増える(雲になる足跡のしきい値を動かす。-1 = 快晴、+1 = 全天)。 */
		ZNPROPERTY()
		float _coverageBias{ 0.0f };

		/** NDF coverage の倍率(雲の芯の濃さ。1 未満で薄く削れた雲になる)。 */
		ZNPROPERTY()
		float _coverageScale{ 1.0f };

		/** 雲頂タイプのバイアス [-1,1](0 stratus … 1 cumulus)。 */
		ZNPROPERTY()
		float _typeBias{ 0.0f };

		/** 雲底タイプのバイアス [-1,1](0 濃い底 … 1 千切れた底)。 */
		ZNPROPERTY()
		float _bottomTypeBias{ 0.0f };

		/** 雲底(NDF 高度範囲 layerMin..layerMax の 0..1)。 */
		ZNPROPERTY()
		float _minHeight01{ 0.15f };

		/** 雲頂の上限(同 0..1)。 */
		ZNPROPERTY()
		float _maxHeight01{ 0.7f };

		/** 塊ごとの高さ変化量。 */
		ZNPROPERTY()
		float _heightVariation{ 1.0f };

		/** 2.5D cirrus(上層雲)の量。 */
		ZNPROPERTY()
		float _cirrusCoverage{ 0.6f };

		/** cirrus の種類 0 streaky / 0.5 wispy / 1 round。 */
		ZNPROPERTY()
		float _cirrusType{ 0.35f };

		/** NDF 生成器の進化速度(雲の形が変わる速さ。0 で静止)。 */
		ZNPROPERTY()
		float _evolutionSpeed{ 1.0f };

		/** 風速 m/s(ノイズと NDF をスクロール)。 */
		ZNPROPERTY()
		float _windSpeedMps{ 6.5f };

		/** 風向(度。スカイ空間 XY 平面)。 */
		ZNPROPERTY()
		float _windDirectionDeg{ 20.0f };

		/** 降水(太陽方向の吸収を増やして暗い雨雲にする)。 */
		ZNPROPERTY()
		float _precipitation{ 0.0f };

		/** 天候状態の変更を何秒かけて遷移するか(0 = 即時)。 */
		ZNPROPERTY()
		float _weatherBlendSeconds{ 0.0f };

		//==== 層 ====

		/** 雲層の下端高度 km(NDF 高度範囲の 0)。 */
		ZNPROPERTY()
		float _layerMinKm{ 0.256f };

		/** 雲層の上端高度 km(NDF 高度範囲の 1)。 */
		ZNPROPERTY()
		float _layerMaxKm{ 2.048f };

		/** cirrus 層の高度 km。 */
		ZNPROPERTY()
		float _cirrusAltitudeKm{ 2.048f };

		/** NDF(天候マップ)1 タイルの 1 辺 km。 */
		ZNPROPERTY()
		float _ndfExtentKm{ 16.0f };

		/** cirrus テクスチャのタイル周期 km。 */
		ZNPROPERTY()
		float _cirrusScaleKm{ 30.0f };

		//==== ノイズ ====

		/** 基本ノイズの周波数 1/km(0.4 = 2.5km タイル)。雲の形は NDF が決めるので、ノイズは表面の房の大きさ。 */
		ZNPROPERTY()
		float _noiseScale{ 1.0f };

		/** 二重折り返し高周波ノイズへ切り替える距離 km(近景の縁の侵食)。 */
		ZNPROPERTY()
		float _hhfDistanceKm{ 0.5f };

		/** 距離 mip の係数(mip = log2(1 + 距離km × これ))。大きいと遠景がぼける。 */
		ZNPROPERTY()
		float _mipDistanceScale{ 0.08f };

		/** billowy ノイズ係数の倍率(1 = 資料どおり 0.3)。 */
		ZNPROPERTY()
		float _billowyScale{ 3.333f };

		//==== ライティング(2022 p46-59) ====

		/** 消散係数 1/km。 */
		ZNPROPERTY()
		float _extinction{ 100.0f };

		/** 2 ローブ HG の前方 g(逆光の縁の輝き)。 */
		ZNPROPERTY()
		float _phaseForwardG{ 0.7f };

		/** 同 後方 g(順光で雲全体が明るくなる。負値)。 */
		ZNPROPERTY()
		float _phaseBackwardG{ -0.2f };

		/** 後方ローブの重み 0..1。 */
		ZNPROPERTY()
		float _phaseLobeMix{ 0.5f };

		/** 多重散乱近似(ms_volume)の DepthPower。 */
		ZNPROPERTY()
		float _msDepthPower{ 0.5f };

		/** 同 HeightPower。 */
		ZNPROPERTY()
		float _msHeightPower{ 0.35f };

		/** 直射の倍率(1 = 物理。明るさは多重散乱オクターブと露出で決まる)。 */
		ZNPROPERTY()
		float _lightEnergyScale{ 1.0f };

		/** 環境光(空 E/(4π) + 地面バウンス/2)の倍率(1 = 物理)。 */
		ZNPROPERTY()
		float _ambientStrength{ 1.0f };

		/** 地面バウンスのアルベド(雲底へ加算)。 */
		ZNPROPERTY()
		float _groundAlbedo{ 0.12f };

		/** 降水 1 あたりの吸収増。 */
		ZNPROPERTY()
		float _rainAbsorption{ 1.0f };

		/** 天頂方向の遮蔽係数(exp(-od × これ)。1 = 物理光学的深さで雲底が真っ黒)。 */
		ZNPROPERTY()
		float _ambientOcclusionScale{ 0.015f };

		/** 多重散乱オクターブ数 1..8(1 = Beer-Lambert のみ)。 */
		ZNPROPERTY()
		int32_t _msOctaves{ 6 };

		/** オクターブごとの光学的深さ倍率。 */
		ZNPROPERTY()
		float _msAttenuation{ 0.7f };

		/** オクターブごとの寄与倍率。 */
		ZNPROPERTY()
		float _msContribution{ 0.6f };

		/** オクターブごとの HG g 倍率。 */
		ZNPROPERTY()
		float _msEccentricity{ 0.5f };

		//==== マーチ予算 ====

		/** 天頂方向のステップ数。 */
		ZNPROPERTY()
		int32_t _stepCountZenith{ 96 };

		/** 地平線方向のステップ数。 */
		ZNPROPERTY()
		int32_t _stepCountHorizon{ 180 };

		/** 太陽方向のサンプル数。 */
		ZNPROPERTY()
		int32_t _lightSampleCount{ 10 };

		/** 太陽方向のマーチ長 km。 */
		ZNPROPERTY()
		float _lightMarchKm{ 0.256f };

		/** 視線方向のマーチ距離上限 km。 */
		ZNPROPERTY()
		float _maxMarchKm{ 20.0f };

		/** ステップ長由来のノイズ LOD 倍率(0 = 無効。遠景の粒立ち抑制)。 */
		ZNPROPERTY()
		float _stepLodScale{ 1.0f };

		//==== 時間再構成 ====

		/** 履歴の混合率(毎フレーム換算)。 */
		ZNPROPERTY()
		float _temporalBlend{ 0.98f };

		/** 遠景 3x3 平均フィルタの開始距離 km。 */
		ZNPROPERTY()
		float _farFilterStartKm{ 12.0f };

		/** 同 全強度までの距離 km。 */
		ZNPROPERTY()
		float _farFilterRangeKm{ 20.0f };

		/** 同 全強度時の混合率(0 = 無効)。 */
		ZNPROPERTY()
		float _farFilterStrength{ 0.7f };

		//==== 雲影 ====

		/** 雲影マップ(太陽光を減光)を描く。 */
		ZNPROPERTY()
		bool _shadowEnabled{ true };

		/** 雲影マップの 1 辺 km。 */
		ZNPROPERTY()
		float _shadowExtentKm{ 32.0f };

		/** 雲影マップの解像度。 */
		ZNPROPERTY()
		int32_t _shadowResolution{ 512 };
	};
}
