#pragma once
#include <ZnCore/Containers/Span.h>
#include <cstdint>

/**
* 地形ブラシの純関数(ProceduralLandscape.md §3.3)。Paint 層の差分(int16、LOD0 セクタ 257²)へストロークを
* 適用する。GPU(Passes/TerrainBrushApply.slang)と同じ式・同じ演算順(FMA なし)で、結果の int16 はバイト一致する
* (RendererTests TerrainEditGpuTest が固定)。I/O なし。
*
* スタンプ = ストローク上の点(ワールド XZ + 筆圧)。テクセルごとに全スタンプの寄与を float で逐次加算し、最後に
* 1 回だけ int16 へ丸める(「+0.5/−0.5 して 0 方向へ切り捨て」)。
* 重み w(d²) = d² ≤ (r·h)² ? 1 : d² ≥ r² ? 0 : 1 − smoothstep((d² − (r·h)²)/(r² − (r·h)²))(h = hardness ∈ [0,1))。
*  距離の二乗で定義する = sqrt を使わない(GPU/CPU の sqrt 丸め差を式から排除する)。
*  - Raise/Lower: acc += ±strength × w × pressure(m)。delta' = clamp(delta + round(acc / unit))。
*  - Flatten   : 合成後の高さ c = base + alpha·unit·delta を target へ k = w × pressure で寄せる
*                (delta' = delta + (target − c)·k / (alpha·unit)。スタンプ順に逐次)。
*  - Smooth    : c を「周囲 (2·r+1)² サンプルの合成高さ(ストローク前 = composed)の平均 m」へ
*                (r = TerrainBrushSmoothRadiusFor(ブラシ半径, 間隔) = 半径の 1/4 をサンプル数にしたもの・1..8)
*                k·s で寄せる(s = clamp(strength, 0, 1))。周囲はセクタをまたいで隣の composed を読む(共有境界の
*                サンプルは両セクタで同じ値になる = 継ぎ目なし)。穴(≥ 3e38)は平均から除き、中心が穴なら触らない。
*  - Erase     : 差分を 0 へ寄せる(d' = d − d·k·s。逐次)。丸めは 0 方向の切り捨て(±1 が残らない)。
*/
namespace zen
{
	enum class TerrainBrushMode : uint32_t
	{
		Raise = 0,
		Lower = 1,
		Flatten = 2,
		Smooth = 3,
		Erase = 4,
		Count = 5,
	};

	struct TerrainBrushStamp final
	{
		float x{ 0.0f };        // ワールド X
		float z{ 0.0f };        // ワールド Z
		float pressure{ 1.0f }; // 0..1
	};

	struct TerrainBrushParams final
	{
		TerrainBrushMode mode{ TerrainBrushMode::Raise };
		float radius{ 8.0f };        // m
		float hardness{ 0.5f };      // 0..1(内側の平坦部の比率)
		float strength{ 0.5f };      // Raise/Lower: 1 スタンプ(筆圧 1)あたりの高さ変化(m)/ Smooth・Erase: 寄せる割合(0..1)
		float targetHeight{ 0.0f };  // Flatten の目標高さ(m。ワールド Y)
		float heightAlpha{ 1.0f };   // Paint 層の alpha(Flatten の換算に使う)
		float heightUnit{ 0.01f };   // int16 1 単位 = m
	};

	inline constexpr uint32_t kTerrainBrushMaxStampsPerDispatch{ 32 };
	/** Smooth の平均をとる半径の上限(サンプル数。8 = 17×17)。 */
	inline constexpr int32_t kTerrainBrushSmoothRadiusMax{ 8 };

	/** Smooth の平均をとる半径(サンプル数)= ブラシ半径の 1/4 を間隔で割って丸めたもの(1..8)。GPU へはこの値を渡す。 */
	[[nodiscard]] int32_t TerrainBrushSmoothRadiusFor(float brushRadius, float spacing) noexcept;

	/** 1 テクセルの重み(距離の二乗から。GPU と同じ式)。 */
	[[nodiscard]] float TerrainBrushWeightSq(float distanceSq, float radius, float hardness) noexcept;

	/**
	* セクタ 1 個へ適用する。sectorOriginX/Z = セクタ (-x,-z) 角のワールド XZ(entity の平行移動込み)、
	* spacing = LOD0 サンプル間隔。baseHeights = 取り込み高さ(float 257²。Raise/Lower/Erase は nullptr 可)。
	* composedNeighborhood = Smooth 用のストローク前の合成高さ(float 257²)を 3×3 セクタ分(添字 = (dz+1)·3 + (dx+1)、
	* 4 = このセクタ。無い隣は nullptr = 自セクタの端でクランプ)。Smooth 以外は nullptr 可。
	* delta は in-place 更新(257²)。
	*/
	void ApplyTerrainBrushToSector(
		const TerrainBrushParams& params, Span<const TerrainBrushStamp> stamps,
		float sectorOriginX, float sectorOriginZ, float spacing,
		const float* baseHeights, int16_t* delta, const float* const* composedNeighborhood = nullptr);

	/**
	* Smooth の周囲平均(ストローク前の合成高さ)。GPU と同じ走査順(z 外側・x 内側)・同じ float 逐次加算。
	* 平均に入るサンプルが無い(全部穴)ときは false。
	*/
	[[nodiscard]] bool TerrainBrushSmoothMean(const float* const* composedNeighborhood, int32_t i, int32_t j, int32_t smoothRadius, float& outMean) noexcept;
}
