#pragma once
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainWorldDataRect
#include <cstdint>

/**
* WorldData 距離場層(Water / Road / Object)の cook 純関数(Docs/Design/ProceduralLandscape.md §4.1 / §4.3)。I/O なし。
*
* **R 打ち切り厳密 EDT**: 出力 = min(最近傍種子までのユークリッド距離, R)。
* 打ち切り半径 R より遠い種子は結果に寄与しない = 出力テクセルは入力占有の半径 R 以内だけに依存する。
* 「差分更新 == 全体更新(バイト一致)」はこの性質(計算法ではなく打ち切り半径)で構造的に成立する。
* JFA は参照した種子集合で誤差が変わり局所/全体の一致を保証できないので不採用(§4.3)。
*
* 計算: 1 次元分離の厳密距離変換(列方向の整数距離 → 行方向の放物線下包絡。Meijster 2000 の整数版)。
* 距離の二乗はテクセル単位の int64 で厳密に求め、平方根は量子化時にだけ float で取る
* (整数の平方根 × spacing → 量子化)。演算はプラットフォームに依らず同じ整数を返す。
*
* 値は u8 の量子化距離。§4.1 の表(R8 = m の対数)に従い Log 符号化を持ち、Linear も選べる。
* Quantize/Dequantize 対がランタイム/エディタを含む単一の真実。
*/
namespace zen
{
	/** 距離の u8 符号化。 */
	enum class TerrainDistanceEncoding : uint8_t
	{
		Linear = 0, // u8 = round(min(d, R) / R × 255)
		Log = 1,    // u8 = round(log2(1 + min(d, R)) / log2(1 + R) × 255)。近距離の分解能を優先(§4.1)
	};

	// ---- 量子化(単一真実)----
	/** 線形: d [m] を [0, R] で打ち切り 0..255 へ。R ≤ 0 は 255。 */
	[[nodiscard]] uint8_t QuantizeTerrainDistance(float distanceMeters, float truncateMeters) noexcept;
	[[nodiscard]] float DequantizeTerrainDistance(uint8_t v, float truncateMeters) noexcept;
	/** 対数: log2(1 + d) / log2(1 + R)。単調・端点 (0 → 0, R → 255) は線形と一致。 */
	[[nodiscard]] uint8_t QuantizeTerrainDistanceLog(float distanceMeters, float truncateMeters) noexcept;
	[[nodiscard]] float DequantizeTerrainDistanceLog(uint8_t v, float truncateMeters) noexcept;
	/** 符号化を選んで量子化(Build/Update が使う入口)。 */
	[[nodiscard]] uint8_t QuantizeTerrainDistanceEncoded(
		float distanceMeters, float truncateMeters, TerrainDistanceEncoding encoding) noexcept;
	[[nodiscard]] float DequantizeTerrainDistanceEncoded(
		uint8_t v, float truncateMeters, TerrainDistanceEncoding encoding) noexcept;

	/** 打ち切り半径のテクセル換算 = ceil(R / spacing)(差分更新のハロ)。spacing/R が非正なら 0。 */
	[[nodiscard]] uint32_t TerrainDistanceHaloTexels(float spacingMeters, float truncateMeters) noexcept;

	/**
	* 全体計算。occupancy(w×h、行優先)の非 0 テクセルが種子(距離 0)。
	* outDistance へ w×h の u8 を書く。種子が無い/R より遠いテクセルは 255。
	*/
	void BuildTruncatedEdt(
		const uint8_t* occupancy, uint32_t width, uint32_t height, float spacingMeters, float truncateMeters,
		uint8_t* outDistance, TerrainDistanceEncoding encoding = TerrainDistanceEncoding::Log);

	/**
	* 差分更新。dirty = 占有が変わった矩形(変更前後の和集合)。dirty をハロ(ceil(R/spacing))分だけ拡張した領域を
	* 全体占有を入力として再計算し既存配列 distance へ書く。戻り値 = 実際に書いた矩形(場の範囲で clamp)。
	* 結果は BuildTruncatedEdt とバイト一致する契約(TerrainCookTests DistanceField.* が固定)。
	*/
	TerrainWorldDataRect UpdateTruncatedEdt(
		const uint8_t* occupancy, uint32_t width, uint32_t height, float spacingMeters, float truncateMeters,
		const TerrainWorldDataRect& dirty, uint8_t* distance,
		TerrainDistanceEncoding encoding = TerrainDistanceEncoding::Log);
}
