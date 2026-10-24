#pragma once
#include <cstddef>
#include <cstdint>

/**
* Procedural 層 = 侵食の CPU 参照実装(Docs/Design/ProceduralLandscape.md §3.1 Procedural 層・§9 L7「熱 + 水力。粒子法」)。
* 純関数・I/O なし。入力 = 下位層の合成結果(float m、穴 = FLT_MAX)、出力 = **新しい高さ場** と Wear/Deposition の u8 マップ。
* cooker は ErosionToLayerDelta で「後 − 前」を Procedural 層の int16 差分に落とし、Wear/Deposition をペイント層へ渡す。
*
* 水力(粒子法): 液滴を dropletCount 個、固定順に逐次シミュレートする。
*  - 開始位置 = 整数ハッシュ(seed, index, salt)から [0, w−1) × [0, h−1)(std::mt19937 は使わない = 決定性/移植性)。
*  - 各ステップ: 現在位置のバイリニア高さ/勾配 → 方向 = dir × inertia − ∇h × (1 − inertia)(正規化。零なら hash 方向)
*    → 1 セル進む → 高さ差 dh → 容量 = max(−dh / spacing, minSedimentCapacity) × speed × water × sedimentCapacityFactor
*    → 登り or 容量超過 = 堆積(移動前の 4 隅へバイリニア)、それ以外 = 侵食(半径 erosionRadius のブラシ。穴/範囲外は
*    除いて重みを正規化 = 質量保存) → speed = sqrt(max(0, speed² − dh × gravity))、water ×= (1 − evaporateSpeed)。
*  - 液滴は寿命切れ・場外・穴に踏み込む・停止で死ぬ。死ぬ時に運んでいる土砂を最後の有効位置へ置く(質量保存)。
*    従って Σ高さ の変化は float の丸め誤差だけ(テストで固定)。
*  - float の演算順は固定(precise)。単一スレッド。同 seed → バイト一致。
*
* 熱(安息角): thermalIterations 回、各セル(穴でない)について 8 近傍との高さ差が talus(thermalTalusTan × 距離)を
* 超える分 = 余剰を集め、thermalRate × 0.5 × max(余剰) を余剰比で低い近傍へ分配する(ダブルバッファ = 順序非依存)。
*
* Wear / Deposition(任意): |後 − 前| の最大値で正規化した u8(wear = 削れた量、deposition = 積もった量。
* 最大変化 0 なら全 0)。ErosionChangeMetric が同じ最大値を返す。
*/
namespace zen
{
	struct TerrainErosionParams final
	{
		uint32_t seed{ 0 };
		uint32_t dropletCount{ 0 };
		uint32_t maxLifetime{ 64 };
		float inertia{ 0.05f };
		float sedimentCapacityFactor{ 4.0f };
		float minSedimentCapacity{ 0.01f };
		float depositSpeed{ 0.3f };
		float erodeSpeed{ 0.3f };
		float evaporateSpeed{ 0.01f };
		float gravity{ 4.0f };
		float initialWater{ 1.0f };
		float initialSpeed{ 1.0f };
		uint32_t erosionRadius{ 3 };
		float thermalTalusTan{ 0.7f }; // 安息角の tan
		float thermalRate{ 0.5f };
		uint32_t thermalIterations{ 8 };
	};

	/**
	* 侵食シミュレーション。heights → outHeights(同じ配列でもよい = in-place)。spacing = サンプル間隔(m)。
	* outWear / outDeposition は nullptr 可(w×h u8)。穴(FLT_MAX)は動かさない。
	*/
	void SimulateTerrainErosion(
		const float* heights, uint32_t width, uint32_t height, float spacing, const TerrainErosionParams& params,
		float* outHeights, uint8_t* outWear, uint8_t* outDeposition);

	/** 「後 − 前」を heightUnit で int16 差分に(±0.5 して 0 方向へ切り捨て・clamp)。どちらかが穴なら 0。 */
	void ErosionToLayerDelta(const float* before, const float* after, size_t count, float heightUnit, int16_t* outDelta) noexcept;

	/** max |後 − 前|(穴は除外)。 */
	[[nodiscard]] float ErosionChangeMetric(const float* before, const float* after, size_t count) noexcept;
}
