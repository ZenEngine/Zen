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
		float maxHeight01{ 0.7f };       // 0.9(厚さ最大 1.5km)は雲量を増やすと雲底が暗く重くなる。0.7 = 最大 1.1km(撮影で 0.9 / 0.7 / 0.55 を比較)。雲頂の上限。ここまで届くのは発達度の高い雲塊だけで、浅い雲は雲底 + 0.2 のまま(生成器が雲塊ごとに振る)
		float heightVariation{ 1.0f };   // 塊ごとの高さ変化量
		float cirrusCoverage{ 0.6f };    // 2.5D cirrus 量
		float cirrusType{ 0.35f };       // 0 streaky / 0.5 wispy / 1 round
		float evolutionSpeed{ 1.0f };    // NDF 生成器の進化速度
		float windSpeedMps{ 6.5f };      // 風速(ノイズと NDF をスクロール)
		float windDirectionDeg{ 20.0f };
		float precipitation{ 0.0f };     // 降水の確率 0..1。吸収を増やす(資料外)。NDF 生成器では種類を最も背の高い雲へ、被覆を 0.7 以上へ寄せる(FW の資料に無く、GPU Pro 7 4.3.3 から補った)
		// NDF 生成器の模様を、NDF の 1 タイル(ndfExtentKm)の中で縦横に何回繰り返すか(1 = 等倍)。大きいほど雲が小さく数が増える。
		// 2022 p70 / p71 / p74 のデバッグ窓(Weather)では、同じ模様が雲景ごとに違う細かさで敷き詰められている(間隔の比 約 1 : 2.4 : 2.6)。
		// 資料にパラメータの名前や式は無い(窓の絵からの読み取り)。整数なのは NDF の継ぎ目を出さないため。巻雲と Influence NDF には掛けない。
		// 天候の切り替えでは補間せず、切り替えの開始時に新しい値へ替わる(整数の途中の値は継ぎ目になる)。
		uint32_t patternRepeat{ 1 };
	};

	/** 雲の見た目パラメータ(天候状態以外)。 */
	struct VolumetricCloudsSettings final
	{
		// 層(2022 p20: NDF Min/Max Height 0..1 → 256m〜2048m。世界スケールに合わせて設定)
		float layerMinKm{ 0.256f };      // 2022 p20 の高度範囲 256m〜2048m
		float layerMaxKm{ 2.048f };
		float cirrusAltitudeKm{ 2.048f }; // [2022 p64]「This all happens at 2048 meters」(雲層の上端と同じ高さ。雲層の上端より下にはしない)
		float ndfExtentKm{ 16.0f };      // 2022 p18
		float cirrusScaleKm{ 30.0f };

		// 風(Forbidden West の資料に無く、前作の資料から補った値。GPU Pro 7「Real-Time Volumetric Cloudscapes」4.3.4 / 2017 p45)
		float windSkewKm{ 0.0f };        // 風による傾き: 雲層の上端で 3D ノイズの読み位置を風下へずらす量(資料の cloud_top_offset = 500 = 0.5 km)。既定 0 = 傾けない。0.5 を既定にすると、FW の式では雲の房がつぶれて輪郭がぼやけた(撮影で 0 / 0.5 / 2 を比較。高さごとに細部の位置がずれ、見上げた視線に沿って平均される)。前作の値は前作のノイズ(128³ + 32³)と雲層 2.5 km での値
		float windRiseRatio{ 0.0f };     // 3D ノイズを流す向きに足す上向きの成分(風速に対する比)。既定 0 = 水平にだけ流す(Forbidden West: [2022 p37] は wind_direction × scroll_offset だけ、配布コードは風の z を 0 にしている)。前作は 0.1(GPU Pro 7 4.3.4 の (0, 0.1, 0))

		// ノイズ
		float noiseScale{ 1.0f };        // 128^3 の周波数(1/km = 1km タイル。主ノイズの房 ≈ 160m・最も細かい房 ≈ 33m)。0.6 は塊全体が中くらいの丸い房に刻まれる(kCloudCoreKeep と一緒に 2026-11-22 再調整)。以前の比較: 0.4 は頭上・近景の雲の面がぼけた塊に見え、0.8 は縁が細片に千切れる(0.4 / 0.6 / 0.8 を 3 視点で撮って決めた)。雲の形は NDF が決め、ノイズは表面を削る房の大きさ(0.3 だと房が雲の塊と同じ大きさになり、近景がぼけた塊に見える)
		float detailNoiseScale{ 6.0f };  // 高周波の 3D ノイズ(32^3)の周波数(1/km)。r.VolumetricClouds.DensityModel 1 のときだけ使う(資料に値は無い)
		float hhfDistanceKm{ 0.5f };     // 二重折り返し高周波へのブレンド距離(2023: 150m。Skies は遠いので延長)
		float mipDistanceScale{ 0.08f }; // mip = log2(1 + dist_km × これ)。画素フットプリント(≈1.6m/km)÷テクセル(19.5m)≈0.08。大きいと遠景がテクセル数個分ぼける
		float billowyScale{ 3.333f };   // billowy の 0.3 係数への倍率(3.333 = 係数 1 = billowy のノイズが密度を 0 まで削れる。1 = 資料の 0.3 で、削る深さが 3 割になり billowy の領域が滑らかな塊になる。既定のノイズは資料の配布ノイズと値の分布が違うので、撮影で決めた 3.333 のまま。逸脱)

		// ライティング(2022 p46-59)
		float extinction{ 100.0f };      // 密度 1 の消散係数(1/km)。資料に値は無い(art)。密度は 2022 p34 の式そのまま(累乗なし)で、濃さはここで合わせる。300 は雲の芯が一様に暗く、房の陰影が消える。60 は雲が透けて柔らかい(撮影で 60 / 100 / 150 / 300 を比較)。密度は雲の本体で 0.2〜0.3 なので、効いている値は 20〜30 /km(晴天の積雲の物理値 約 45 /km と同じ桁)。ノイズの値や被覆の範囲を変えたら合わせ直すこと(密度の大きさが変わる)
		float phaseForwardG{ 0.7f };     // 2 ローブ HG 前方 g
		float phaseBackwardG{ -0.2f };   // 同 後方 g
		float phaseLobeMix{ 0.5f };      // 後方ローブの重み
		float msDepthPower{ 0.5f };      // cMultipleScatteringDepthPower
		float msHeightPower{ 0.35f };    // cMultipleScatteringHeightPower
		float lightEnergyScale{ 1.0f };  // 直射倍率(1 = 物理。多重散乱オクターブが明るさを担う)
		float ambientStrength{ 1.0f };        // 環境光倍率(1 = 物理: 空 E/(4π) + 地面バウンス/2)
		float groundAlbedo{ 0.12f };     // 地面の照り返し(白い光)。植生〜土の 0.1〜0.2 の範囲。0.25 では雲の影側の青み(空の色)を打ち消す
		float rainAbsorption{ 1.0f };
		float ambientOcclusionScale{ 0.015f }; // 天頂方向の遮蔽 exp(-od × これ)。1 = 物理光学的深さ(雲底が真っ黒)
		uint32_t msOctaves{ 6 };          // 多重散乱オクターブ数 1..8(1 = Beer-Lambert のみ)
		float msAttenuation{ 0.7f };      // オクターブごとの光学的深さ倍率。小さいほど太陽の白い光が雲の奥まで届く(0.4 では影側まで白くなり陰影が消える。0.6 では影の青みが薄い)
		float msContribution{ 0.6f };     // オクターブごとの寄与倍率。0.5 では順光の雲が灰色に沈む。直射・環境光の倍率は 1 のまま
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
		float maxMarchKm{ 20.0f };

		// 時間再構成(2022 p81: 4x4 の 1/16 更新)
		// 1/16 更新では担当画素の新サンプルの重み = 1 - blend^16(0.95 → 0.56、0.98 → 0.28)。0.95 は実質 2 回ぶんしか平均されず粒が残る。
		// 0.98 は静止・カメラ回転・風 6.5 / 30 m/s で残像の差が出なかった(CloudImageAb の --cloud-ab-yawrate / --cloud-ab-dt で撮影)。
		float temporalBlend{ 0.98f };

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
	* Influence NDF(Nubis Evolved 2022 p74-76): 手続き生成の雲分布に重ねる、形の指定。
	* A = (coverage, bottomType, topType, minHeight01)、B = (maxHeight01, 未使用, 未使用, 低層雲のマスク)。
	* SRV は bindless の番号(0xFFFFFFFF = 無し)。今は生成器の中(NDF のタイル座標)で合成する。
	* 世界座標の窓への焼き込みと、地域ごとのコンポーネントからの供給は未実装(VolumetricClouds_NubisGap.md)。
	*/
	struct CloudInfluenceNdf final
	{
		uint32_t srvA{ 0xFFFFFFFFu };
		uint32_t srvB{ 0xFFFFFFFFu };
		float strength{ 1.0f };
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

		/** Influence NDF を設定する(SRV が無効なら「無し」)。描画側は毎フレームこの値をパスへ渡す。 */
		void SetInfluenceNdf(const CloudInfluenceNdf& influence) noexcept { _influence = influence; }
		[[nodiscard]] const CloudInfluenceNdf& InfluenceNdf() const noexcept { return _influence; }

		/** 低周波の 3D ノイズ(128^3 RGBA8・mip 付き)を外部のテクスチャで置き換える(SRV が無効なら焼いたノイズを使う)。ノイズの中身を差し替えて絵を比べる検証用。 */
		void SetBaseNoiseOverride(uint32_t srv) noexcept { _baseNoiseOverrideSrv = srv; }
		[[nodiscard]] uint32_t BaseNoiseOverride() const noexcept { return _baseNoiseOverrideSrv; }

		[[nodiscard]] bool IsActive() const noexcept { return _active; }
		[[nodiscard]] const VolumetricCloudsParams& Parameters() const noexcept { return _params; }
		/** SetParameters/ClearParameters ごとに進む番号(描画側の変更検出用。0 は取らない)。 */
		[[nodiscard]] uint32_t Revision() const noexcept { return _revision; }

	private:
		VolumetricCloudsParams _params{};
		CloudInfluenceNdf _influence{};
		uint32_t _baseNoiseOverrideSrv{ 0xFFFFFFFFu };
		uint32_t _revision{ 1 };
		bool _active{ false };
	};
}
