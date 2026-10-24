#pragma once
#include <ZnEngine/Entity/EntityComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <cstdint>

namespace zen
{
	/**
	* 風の強さプリセット(アーティスト向け。Beaufort 風力階級を粗く 5 段に)。OceanComponent の
	* WindPreset が 0 以外なら、風速/フェッチ/振幅/choppiness/泡しきい値を個別値の代わりにこれで埋める
	* (結線層 RenderSceneBinder::SyncOcean が適用。個別値は保持されるので 0 に戻せば元に戻る)。
	* **波高はスペクトルの物理値(amplitude 1)が基準**。風の段は amplitude 1 のまま風速/フェッチで波高が決まり、
	* 迫力が欲しい海は演出プリセット(Dramatic = amplitude/choppiness > 1)で強める。
	*/
	struct OceanWindPreset final
	{
		const char8_t* name;
		float windSpeed;     // U10(m/s)
		float fetchKm;
		float amplitude;
		float choppiness;
		float foamThreshold; // J < 値で泡(低いほど泡が少ない)
		float swell;         // うねり 0..1(長波の方向集中)
	};

	inline constexpr OceanWindPreset kOceanWindPresets[]{
		{ u8"Custom", 0.0f, 0.0f, 0.0f, 0.0f, 0.0f, 0.0f },       // 0 = 個別値
		{ u8"Calm", 3.0f, 30.0f, 1.0f, 0.6f, 0.55f, 0.3f },        // 凪(さざ波)
		{ u8"Breeze", 6.0f, 60.0f, 1.0f, 0.8f, 0.7f, 0.4f },       // 軽風
		{ u8"Moderate", 9.0f, 100.0f, 1.0f, 1.0f, 0.8f, 0.5f },    // 中風(既定相当)
		{ u8"Fresh", 13.0f, 150.0f, 1.0f, 1.1f, 0.9f, 0.6f },      // 強風(白波多め)
		{ u8"Storm", 20.0f, 300.0f, 1.0f, 1.25f, 1.0f, 0.7f },     // 暴風
		// 演出: Moderate の波高/横変位を √2 倍(2026-09-15 の波高正規化より前の見た目。泡は choppiness 側で同じだけ出る)。
		// 末尾に追加 = 保存済みレベルのプリセット index は変わらない。
		{ u8"Dramatic", 9.0f, 100.0f, 1.41f, 1.41f, 0.8f, 0.5f },
	};
	inline constexpr int32_t kOceanWindPresetCount{ static_cast<int32_t>(sizeof(kOceanWindPresets) / sizeof(kOceanWindPresets[0])) };

	/**
	* FFT 海洋コンポーネント(Docs/Design/Ocean.md)。1 世界 1 個(2 個目は描画側が拒否して警告)。
	* entity の TransformComponent の **Y だけ**を海面高度に使う(XZ/回転/スケールは無視。FFT の位相原点は世界原点)。
	* アセットは持たず全パラメータがここ。描画は RenderSceneBinder → OceanFeature(ノード=通常の meshlet インスタンス
	* + 毎フレーム GPU 生成頂点)。表示保証は r.VisBuffer 1。
	*/
	ZNCLASS(RequireComponent = TransformComponent, AddComponentMenu = "Rendering/Environment/Ocean")
	class ZNENGINE_API OceanComponent : public EntityComponent
	{
		ZEN_REFLECT_BODY()
	public:
		[[nodiscard]] float WindSpeed() const noexcept { return _windSpeed; }
		void SetWindSpeed(float value) noexcept { _windSpeed = value; MarkChanged(); }
		[[nodiscard]] float WindDirectionDegrees() const noexcept { return _windDirectionDegrees; }
		void SetWindDirectionDegrees(float value) noexcept { _windDirectionDegrees = value; MarkChanged(); }
		[[nodiscard]] float FetchKm() const noexcept { return _fetchKm; }
		void SetFetchKm(float value) noexcept { _fetchKm = value; MarkChanged(); }
		[[nodiscard]] float Swell() const noexcept { return _swell; }
		void SetSwell(float value) noexcept { _swell = value; MarkChanged(); }
		[[nodiscard]] float SwellWavelengthMeters() const noexcept { return _swellWavelengthMeters; }
		void SetSwellWavelengthMeters(float value) noexcept { _swellWavelengthMeters = value; MarkChanged(); }
		[[nodiscard]] float SwellDirectionOffsetDegrees() const noexcept { return _swellDirectionOffsetDegrees; }
		void SetSwellDirectionOffsetDegrees(float value) noexcept { _swellDirectionOffsetDegrees = value; MarkChanged(); }
		[[nodiscard]] float Amplitude() const noexcept { return _amplitude; }
		void SetAmplitude(float value) noexcept { _amplitude = value; MarkChanged(); }
		[[nodiscard]] float Choppiness() const noexcept { return _choppiness; }
		void SetChoppiness(float value) noexcept { _choppiness = value; MarkChanged(); }
		[[nodiscard]] float PatchLengthMeters() const noexcept { return _patchLengthMeters; }
		void SetPatchLengthMeters(float value) noexcept { _patchLengthMeters = value; MarkChanged(); }
		[[nodiscard]] int32_t Resolution() const noexcept { return _resolution; }
		void SetResolution(int32_t value) noexcept { _resolution = value; MarkChanged(); }
		[[nodiscard]] int32_t Seed() const noexcept { return _seed; }
		void SetSeed(int32_t value) noexcept { _seed = value; MarkChanged(); }
		[[nodiscard]] float FoamThreshold() const noexcept { return _foamThreshold; }
		void SetFoamThreshold(float value) noexcept { _foamThreshold = value; MarkChanged(); }
		[[nodiscard]] float LodDistanceScale() const noexcept { return _lodDistanceScale; }
		void SetLodDistanceScale(float value) noexcept { _lodDistanceScale = value; MarkChanged(); }
		[[nodiscard]] float DeepColorR() const noexcept { return _deepColorR; }
		[[nodiscard]] float DeepColorG() const noexcept { return _deepColorG; }
		[[nodiscard]] float DeepColorB() const noexcept { return _deepColorB; }
		[[nodiscard]] float Roughness() const noexcept { return _roughness; }
		void SetRoughness(float value) noexcept { _roughness = value; MarkChanged(); }
		[[nodiscard]] float FoamRoughness() const noexcept { return _foamRoughness; }
		void SetFoamRoughness(float value) noexcept { _foamRoughness = value; MarkChanged(); }
		/** 風プリセット index(0 = Custom = 個別値。1..kOceanWindPresetCount-1 = kOceanWindPresets)。 */
		[[nodiscard]] int32_t WindPreset() const noexcept { return _windPreset; }
		void SetWindPreset(int32_t value) noexcept { _windPreset = value; MarkChanged(); }
		/** 有効なプリセット(0 と範囲外は nullptr = 個別値を使う)。 */
		[[nodiscard]] const OceanWindPreset* ActiveWindPreset() const noexcept
		{
			return (_windPreset > 0 && _windPreset < kOceanWindPresetCount) ? &kOceanWindPresets[_windPreset] : nullptr;
		}

		/**
		* SingleLayerWater マテリアル(未設定 = 組み込み既定の水面)。マテリアルエディタで
		* Blend Mode = Single Layer Water にしたグラフを割り当てる(散乱色/吸収/屈折/泡等がグラフ側)。
		* binder が解決ポインタを書き戻してキャッシュするため可変参照も公開する(MeshComponent と同形)。
		*/
		[[nodiscard]] const TResourcePtr<ResMaterial>& Material() const noexcept { return _material; }
		[[nodiscard]] TResourcePtr<ResMaterial>& Material() noexcept { return _material; }

	private:
		ZNPROPERTY() float _windSpeed{ 8.0f };            // U10(m/s)
		ZNPROPERTY() float _windDirectionDegrees{ 0.0f }; // XZ 平面の風向(0 = +X)
		ZNPROPERTY() float _fetchKm{ 100.0f };            // フェッチ(km)
		ZNPROPERTY() float _swell{ 0.5f };                // うねり 0..1(長波の方向集中 + うねり成分 Hs = 1.2m × swell)
		ZNPROPERTY() float _swellWavelengthMeters{ 200.0f };      // うねり成分のピーク波長(m。周期 ≈ 11s)
		ZNPROPERTY() float _swellDirectionOffsetDegrees{ 25.0f }; // 風向からのうねり方向のずれ(度。交差する波列)
		ZNPROPERTY() float _amplitude{ 1.0f };            // 波高倍率(1 = スペクトルどおりの物理的な波高。> 1 は演出)
		ZNPROPERTY() float _choppiness{ 1.0f };           // 横変位倍率(λ)
		ZNPROPERTY() float _patchLengthMeters{ 256.0f };  // FFT パッチ長(= LOD0 ノード辺長)
		ZNPROPERTY() int32_t _resolution{ 256 };          // 128 / 256 / 512
		ZNPROPERTY() int32_t _seed{ 0 };
		ZNPROPERTY() float _foamThreshold{ 0.8f };        // Jacobian < 値で泡
		ZNPROPERTY() float _lodDistanceScale{ 1.0f };
		ZNPROPERTY() float _deepColorR{ 0.005f };
		ZNPROPERTY() float _deepColorG{ 0.03f };
		ZNPROPERTY() float _deepColorB{ 0.06f };
		ZNPROPERTY() float _roughness{ 0.05f };
		ZNPROPERTY() float _foamRoughness{ 0.6f };         // 白波部の粗さ(組み込み既定水面用。マテリアル使用時はピンが優先)
		ZNPROPERTY() int32_t _windPreset{ 0 };              // 0=Custom / 1 Calm / 2 Breeze / 3 Moderate / 4 Fresh / 5 Storm / 6 Dramatic
		ZNPROPERTY() TResourcePtr<ResMaterial> _material{}; // SingleLayerWater(未設定 = 組み込み既定)
	};
}
