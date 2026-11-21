#pragma once
#include <ZnRenderer/RendererApi.h>
#include <cstdint>

namespace zen
{
	/**
	* 天候状態 = NDF 生成器のリアルタイムパラメータ(Nubis Evolved 2022 p70-78: 生成器のパラメータ組を
	* 天候状態として切り替え、Influence NDF で art 部分を保つ)。天候サイクル/ゾーン切替はゲームプレイ側。
	*/
	struct CloudWeatherState final
	{
		float coverageBias{ 0.0f };      // 雲量のバイアス [-1,1](雲になる足跡のしきい値を動かす。-1 = 快晴、+1 = 全天)
		float coverageScale{ 1.0f };     // NDF coverage の倍率(芯の濃さ)
		float typeBias{ 0.0f };          // top type バイアス [-1,1](0 stratus … 1 cumulus)
		float bottomTypeBias{ 0.0f };    // bottom type バイアス [-1,1](0 濃い底 … 1 千切れた底)
		float minHeight01{ 0.15f };      // 雲底(NDF 高度範囲の 0..1)
		float maxHeight01{ 0.65f };      // 雲頂の上限(0.85 では幅より背の高い塔になる。幅 2〜4km・厚さ 1km 前後の積雲に合わせた値)
		float heightVariation{ 1.0f };   // 塊ごとの高さ変化量
		float cirrusCoverage{ 0.6f };    // 2.5D cirrus 量
		float cirrusType{ 0.35f };       // 0 streaky / 0.5 wispy / 1 round
		float evolutionSpeed{ 1.0f };    // NDF 生成器の進化速度
		float windSpeedMps{ 6.5f };      // 風速(ノイズと NDF をスクロール)
		float windDirectionDeg{ 20.0f };
		float precipitation{ 0.0f };     // 吸収増(資料外)
	};

	/** 雲の見た目パラメータ(天候状態以外)。 */
	struct VolumetricCloudsSettings final
	{
		// 層(2022 p20: NDF Min/Max Height 0..1 → 256m〜2048m。世界スケールに合わせて設定)
		float layerMinKm{ 0.4f };        // 2022 p20 の 256m〜2048m に近い低い層(0.8〜3.2km では雲が遠く小さく見える)
		float layerMaxKm{ 2.4f };
		float cirrusAltitudeKm{ 3.2f };  // 2022 p64: 範囲の上端
		float ndfExtentKm{ 16.0f };      // 2022 p18
		float cirrusScaleKm{ 30.0f };

		// ノイズ
		float noiseScale{ 0.4f };        // 128^3 の周波数(1/km = 2.5km タイル。最も細かい房 ≈ 80m)。雲の形は NDF が決め、ノイズは表面を削る房の大きさ(0.3 だと房が雲の塊と同じ大きさになり、近景がぼけた塊に見える)
		float hhfDistanceKm{ 0.5f };     // 二重折り返し高周波へのブレンド距離(2023: 150m。Skies は遠いので延長)
		float mipDistanceScale{ 0.08f }; // mip = log2(1 + dist_km × これ)。画素フットプリント(≈1.6m/km)÷テクセル(19.5m)≈0.08。大きいと遠景がテクセル数個分ぼける
		float billowyScale{ 3.333f };   // billowy の 0.3 係数への倍率(3.333 = 係数 1 = wispy と同じ値域。0.3 は 2023 のボクセル雲の sharpen とセットの値で、Skies では billowy 域の密度が消える。逸脱)

		// ライティング(2022 p46-59)
		float extinction{ 130.0f };      // 密度 1 の消散係数(1/km)。資料に値は無い(art)。85 では縁の薄い帯が広くぼけ、芯の自己遮蔽も弱い(撮影 A/B で決めた値)
		float phaseForwardG{ 0.7f };     // 2 ローブ HG 前方 g
		float phaseBackwardG{ -0.2f };   // 同 後方 g
		float phaseLobeMix{ 0.5f };      // 後方ローブの重み
		float msDepthPower{ 0.5f };      // cMultipleScatteringDepthPower
		float msHeightPower{ 0.35f };    // cMultipleScatteringHeightPower
		float lightEnergyScale{ 1.0f };  // 直射倍率(1 = 物理。多重散乱オクターブが明るさを担う)
		float ambientStrength{ 1.0f };        // 環境光倍率(1 = 物理: 空 E/(4π) + 地面バウンス/2)
		float groundAlbedo{ 0.25f };
		float rainAbsorption{ 1.0f };
		float ambientOcclusionScale{ 0.05f }; // 天頂方向の遮蔽 exp(-od × これ)。1 = 物理光学的深さ(雲底が真っ黒)
		uint32_t msOctaves{ 6 };          // 多重散乱オクターブ数 1..8(1 = Beer-Lambert のみ)
		float msAttenuation{ 0.6f };      // オクターブごとの光学的深さ倍率(0.4 まで下げると影側まで白くなり陰影が消える)
		float msContribution{ 0.65f };    // オクターブごとの寄与倍率。od = 0 の総和 ≈ 2.6 = 順光の厚い雲の輝度が E/π の 0.65 倍前後(実物の積雲のアルベド 0.6〜0.8)。0.5 では総和 2.0 で灰色に沈む。直射・環境光の倍率は 1 のまま
		float msEccentricity{ 0.5f };     // オクターブごとの HG g 倍率
		float stepLodScale{ 1.0f };       // ステップ長由来の noise LOD 倍率(0 = 無効)
		float farFilterStartKm{ 12.0f };  // 時間再構成の遠景 3x3 平均: 開始距離
		float farFilterRangeKm{ 20.0f };  // 同: 全強度までの距離
		float farFilterStrength{ 0.7f };  // 同: 全強度時の混合率

		// マーチ(2022 p183 PS5)
		uint32_t stepCountZenith{ 96 };
		uint32_t stepCountHorizon{ 180 };
		uint32_t lightSampleCount{ 10 };
		float lightMarchKm{ 0.256f };
		float maxMarchKm{ 50.0f };

		// 時間再構成(2022 p81: 4x4 の 1/16 更新)
		float temporalBlend{ 0.95f };

		// 雲影(資料外)
		bool shadowEnabled{ true };
		float shadowExtentKm{ 32.0f };
		uint32_t shadowResolution{ 512 };
	};

	/**
	* VolumetricCloudsFeature へ渡す 1 まとまり(= VolumetricCloudComponent のプロパティ全体)。
	* weather は「目標」で、描画側が weatherBlendSeconds かけて現在値を lerp する(0 = 即時)。
	*/
	struct VolumetricCloudsParams final
	{
		CloudWeatherState weather{};
		VolumetricCloudsSettings settings{};
		float weatherBlendSeconds{ 0.0f };
	};

	/**
	* ボリューメトリック雲の FeatureProcessor。**単一レコードの保持型**(SkyAtmosphereFeature と同型):
	* World 側の VolumetricCloudComponent から結線層(RenderSceneBinder)が Set/Clear するパラメータを持つ。
	* GPU 資源(ノイズ/NDF/履歴/PSO)はビューポート単位の VolumetricCloudsPass(RenderPipeline 所有)が持ち、
	* 毎フレーム Revision() の変化でここから取り込む。IsActive() = false のシーンには雲を描かない
	* (component を置かなければ雲は出ない)。
	*/
	class ZNRENDERER_API VolumetricCloudsFeature final
	{
	public:
		/** RenderScene の型キー登録名(RenderScene::Get<T>/Find<T>)。 */
		static constexpr const char8_t* kFeatureName{ u8"VolumetricCloudsFeature" };

		VolumetricCloudsFeature() = default;
		VolumetricCloudsFeature(const VolumetricCloudsFeature&) = delete;
		VolumetricCloudsFeature& operator=(const VolumetricCloudsFeature&) = delete;

		/** パラメータを設定する(結線層が component 同期時に呼ぶ)。以後 IsActive() = true、Revision() が進む。 */
		void SetParameters(const VolumetricCloudsParams& params) noexcept
		{
			_params = params;
			_active = true;
			++_revision;
			if (_revision == 0) { ++_revision; } // 0 は「未取り込み」の番兵
		}

		/** 雲を外す(component 削除時)。以後 IsActive() = false で雲パスは積まれない。 */
		void ClearParameters() noexcept
		{
			_active = false;
			++_revision;
			if (_revision == 0) { ++_revision; }
		}

		[[nodiscard]] bool IsActive() const noexcept { return _active; }
		[[nodiscard]] const VolumetricCloudsParams& Parameters() const noexcept { return _params; }
		/** SetParameters/ClearParameters ごとに進む番号(描画側の変更検出用。0 は取らない)。 */
		[[nodiscard]] uint32_t Revision() const noexcept { return _revision; }

	private:
		VolumetricCloudsParams _params{};
		uint32_t _revision{ 1 };
		bool _active{ false };
	};
}
