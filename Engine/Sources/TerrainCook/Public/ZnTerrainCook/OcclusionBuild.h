#pragma once
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainWorldDataRect
#include <cstdint>

/**
* WorldData Occlusion / Illumination 層の cook 純関数(Docs/Design/ProceduralLandscape.md §4.1)。I/O なし。
* 解像度非依存(高さ場 w×h と spacing を受け取る。§4.1 の表では 2 m 層)。
*
* 依存範囲(§4.3「有限範囲」): 出力テクセルは高さ場の半径 scanRange 以内だけに依存する。
* 差分更新 = dirty 矩形をハロ(ceil(scanRange / spacing) テクセル)分だけ拡張して再計算 → 全体再計算とバイト一致。
*
* 決定性: 方位ごとの走査オフセットは整数テクセル(i 歩目 = round(i·cosθ), round(i·sinθ))。
* float は「高さ差 / 距離」の水平線正接の比較だけで、演算順は固定(方位 0..N−1 の順に加算)。
* 穴(FLT_MAX)は遮蔽しないものとして読み飛ばし、穴テクセル自身の出力は 0。
*/
namespace zen
{
	struct TerrainOcclusionParams final
	{
		uint32_t directionCount{ 8 }; // 方位数(等間隔。θ_k = 2π k / N、+x から +z へ)
		float scanRangeMeters{ 32.0f }; // 走査距離(層定数 = ハロ)
		float maxSlopeTan{ 1.0f };      // 水平線正接の上限(この値で遮蔽 1.0 に飽和)
	};

	struct TerrainIlluminationParams final
	{
		float sunAzimuthRadians{ 0.0f };   // 太陽の方位(+x = 0、+z へ正回転)。この方向へ走査する
		float sunElevationRadians{ 0.5f }; // 太陽の仰角
		float scanRangeMeters{ 32.0f };    // 走査距離(層定数 = ハロ)
		/**
		* 軟帯(正接単位)。水平線正接 tH と太陽正接 tS の差で 0..1 を作る:
		* lit = clamp(0.5 + (tS − tH) / softnessTan, 0, 1)(tH = tS で 0.5、tH ≥ tS + soft/2 で 0、tH ≤ tS − soft/2 で 1)。
		* softnessTan ≤ 0 は硬い段差(tH < tS → 1、それ以外 0)。
		*/
		float softnessTan{ 0.05f };
	};

	// ---- 量子化(単一真実: 0..1 → u8、+0.5 切り捨て)----
	[[nodiscard]] uint8_t QuantizeTerrainOcclusion(float occlusion01) noexcept;
	[[nodiscard]] float DequantizeTerrainOcclusion(uint8_t v) noexcept;

	/** 走査ハロ(テクセル)= ceil(scanRange / spacing)。非正なら 0。 */
	[[nodiscard]] uint32_t TerrainOcclusionHaloTexels(float spacing, float scanRangeMeters) noexcept;

	/**
	* (x,z) から方位 (dirX, dirZ)(単位ベクトル)へ整数歩で走査した水平線の正接 max((h_i − h_0) / dist_i)。
	* 遮蔽物が無い(全て下り)なら負値もあり得る(呼び手が clamp する)。穴・場外は読み飛ばす。h_0 が穴なら 0。
	*/
	[[nodiscard]] float ComputeTerrainHorizonTan(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, double dirX, double dirZ, float scanRangeMeters) noexcept;

	/** 遮蔽 0..1 = 方位平均 clamp(max(tH, 0) / maxSlopeTan, 0, 1)。 */
	[[nodiscard]] float ComputeTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainOcclusionParams& params) noexcept;

	/** 日照 0..1(TerrainIlluminationParams::softnessTan 参照)。 */
	[[nodiscard]] float ComputeTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainIlluminationParams& params) noexcept;

	/** 全体計算: w×h の u8。 */
	void BuildTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainOcclusionParams& params, uint8_t* outOcclusion);
	void BuildTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainIlluminationParams& params, uint8_t* outIllumination);

	/**
	* 差分更新: dirty(高さが変わった矩形)をハロ分拡張した領域だけを再計算して既存配列へ書く。
	* 戻り値 = 実際に書いた矩形。結果は Build* とバイト一致する契約(TerrainCookTests Occlusion.* が固定)。
	*/
	TerrainWorldDataRect UpdateTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainOcclusionParams& params, const TerrainWorldDataRect& dirty, uint8_t* occlusion);
	TerrainWorldDataRect UpdateTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainIlluminationParams& params, const TerrainWorldDataRect& dirty, uint8_t* illumination);
}
