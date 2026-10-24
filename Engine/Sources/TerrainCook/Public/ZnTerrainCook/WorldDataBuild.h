#pragma once
#include <ZnCore/Containers/Span.h>
#include <ZnTerrainCook/TerrainBuild.h>
#include <ZnTerrainCook/TerrainProduct.h>
#include <cstdint>
#include <vector>

/**
* WorldData 派生層の cook 純関数(Docs/Design/ProceduralLandscape.md §4)。I/O なし。
* L0 = Height 由来の局所層 2 枚(Slope / Curvature)。値は量子化済み整数(u8)として product に置き、
* 配置(焼き/実行時)と地表合成は同じ整数を読む。
*
* 依存範囲(§4.3「局所」): 出力テクセルは入力高さの半径 1 サンプル(ハロ)以内だけに依存する。
* 差分更新 = dirty 矩形をハロ分だけ拡張して再計算 → 全体再計算とバイト一致(TerrainCookTests が固定)。
* セクタ境界の一致は「全体高さ場で計算してからスライスする」ことで構造的に保証する。
*/
namespace zen
{
	/**
	* product に置く u8 の WorldData 層(TerrainNodeRecord の *Chunk と 1:1。並びは Engine の TerrainWorldDataSlot から
	* Height/MaterialId を除いたもの)。Slope/Curvature = 本ヘッダの純関数、Flow = FlowBuild.h、Occlusion = OcclusionBuild.h、Relief / SunExposure = TopographyBuild.h、
	* Distance* = DistanceField.h、Occupancy/Paint/Biome = 入力 bulk をそのまま(cooker が持ち上げてスライス)。
	*/
	enum class TerrainWorldDataLayer : uint32_t
	{
		Slope = 0,     // 傾斜(度)。u8 = round(deg / 90 * 255)
		Curvature = 1, // 2 次差分(サンプル単位の勾配変化 = (Σ隣 − 4h) / spacing)。u8 = 128 + round(clamp(c / range, −1, 1) * 127)
		Flow = 2,
		Occlusion = 3,
		DistanceWater = 4,
		DistanceRoad = 5,
		DistanceObject = 6,
		Occupancy = 7,
		Paint0 = 8,
		Paint1 = 9,
		Paint2 = 10,
		Paint3 = 11,
		BiomeId = 12,
		BiomeWeight = 13,
		Relief = 14,      // 起伏 = 高さ − 半径内の平均(TopographyBuild.h。128 中心)
		SunExposure = 15, // 日当たり 0..1(TopographyBuild.h。1 日の太陽の弧の直達光平均)
		Count = 16,
	};
	inline constexpr uint32_t kTerrainWorldDataLayerCount{ static_cast<uint32_t>(TerrainWorldDataLayer::Count) };
	/** BuildTerrainWorldDataField / BuildTerrainWorldDataNodes が埋める高さ由来の局所層(Slope, Curvature)の個数。 */
	inline constexpr uint32_t kTerrainWorldDataHeightDerivedLayerCount{ 2 };

	/** record の層 → bulk chunk 行番号(kTerrainInvalidChunk = 無し)。record の *Chunk フィールドへの唯一の写像。 */
	[[nodiscard]] uint32_t TerrainNodeWorldDataChunk(const TerrainNodeRecord& node, TerrainWorldDataLayer layer) noexcept;
	void SetTerrainNodeWorldDataChunk(TerrainNodeRecord& node, TerrainWorldDataLayer layer, uint32_t chunk) noexcept;
	inline constexpr float kTerrainSlopeMaxDegrees{ 90.0f };
	/** 曲率の量子化レンジ(1.0 = 隣接サンプル間で勾配が 1.0(45°)変わる)。 */
	inline constexpr float kTerrainCurvatureRange{ 1.0f };
	inline constexpr uint8_t kTerrainCurvatureZero{ 128 };

	/** 層ごとのハロ(入力高さの依存半径、サンプル単位)。 */
	[[nodiscard]] constexpr uint32_t TerrainWorldDataHalo(TerrainWorldDataLayer layer) noexcept
	{
		switch (layer)
		{
		case TerrainWorldDataLayer::Slope: return 1;
		case TerrainWorldDataLayer::Curvature: return 1;
		default: return 0;
		}
	}
	inline constexpr uint32_t kTerrainWorldDataMaxHalo{ 1 };

	/** 半開矩形 [x0, x1) × [z0, z1)(サンプル座標)。 */
	struct TerrainWorldDataRect final
	{
		uint32_t x0{ 0 };
		uint32_t z0{ 0 };
		uint32_t x1{ 0 };
		uint32_t z1{ 0 };
		[[nodiscard]] bool Empty() const noexcept { return x1 <= x0 || z1 <= z0; }
	};

	// ---- 量子化(単一真実。ランタイム/エディタの逆変換もここを使う)----
	/**
	* 傾斜の量子化は **勾配の二乗 g² としきい値表** で決める(u8 = g² ≥ threshold[k] を満たす k の個数)。
	* threshold[k] = tan²((k+0.5)/255 × 90°)(k = 0..254。double で作って float に落とす)。
	* atan を使わないので GPU(Passes/TerrainWorldDataGen)と CPU が同じ float 比較で同じ整数になる(バイト一致契約)。
	* QuantizeTerrainSlope(degrees) は同じ表を通す(atan→round と境界の測度 0 を除き同値)。
	*/
	[[nodiscard]] Span<const float> TerrainSlopeGradientSqThresholds() noexcept; // 255 要素
	[[nodiscard]] uint8_t QuantizeTerrainSlopeGradientSq(float gradientSq) noexcept;
	[[nodiscard]] uint8_t QuantizeTerrainSlope(float degrees) noexcept;
	[[nodiscard]] float DequantizeTerrainSlope(uint8_t v) noexcept;
	[[nodiscard]] uint8_t QuantizeTerrainCurvature(float curvature) noexcept;
	[[nodiscard]] float DequantizeTerrainCurvature(uint8_t v) noexcept;

	/**
	* 高さ場 (w×h、行優先、spacing m) の (x,z) における傾斜(度)。中央差分、境界は片側差分(index clamp)。
	* 穴(FLT_MAX)が参照範囲にあれば 0。
	*/
	[[nodiscard]] float ComputeTerrainSlopeDegrees(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept;
	/** 同 (x,z) の勾配の二乗 |∇h|²(量子化の入力。GPU と同じ演算順)。穴があれば 0。 */
	[[nodiscard]] float ComputeTerrainSlopeGradientSq(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept;

	/** 同 (x,z) の曲率(Σ4 隣 − 4h) / spacing。境界は線形外挿(平面で 0)。穴があれば 0。 */
	[[nodiscard]] float ComputeTerrainCurvature(
		const float* heights, uint32_t width, uint32_t height, float spacing, uint32_t x, uint32_t z) noexcept;

	/** 全体計算: 各層 w×h の u8 を埋める(nullptr の層はスキップ)。 */
	void BuildTerrainWorldDataField(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint8_t* outSlope, uint8_t* outCurvature);

	/**
	* 差分更新: dirty 矩形(高さが変わった範囲)をハロ分だけ拡張した領域だけを再計算して既存配列へ書く。
	* 戻り値 = 実際に書き換えた矩形(場の範囲で clamp)。結果は BuildTerrainWorldDataField とバイト一致する契約。
	*/
	TerrainWorldDataRect UpdateTerrainWorldDataField(
		const float* heights, uint32_t width, uint32_t height, float spacing, const TerrainWorldDataRect& dirty,
		uint8_t* slope, uint8_t* curvature);

	/**
	* ノード列(BuildTerrainNodes の結果)に対応する各層の 257² u8。LOD0 = 全体場からスライス、
	* LOD1.. = 子 4 個から 2:1 間引き(高さ/マテリアル ID と同じ規則 = mip 相当)。
	* index = [layer][node]。
	*/
	struct TerrainWorldDataNodeBuild final
	{
		std::vector<std::vector<uint8_t>> layers[kTerrainWorldDataLayerCount]{};
	};
	[[nodiscard]] TerrainWorldDataNodeBuild BuildTerrainWorldDataNodes(
		const TerrainNodeBuild& nodes, uint32_t sectorsX, uint32_t sectorsZ, uint32_t lodCount,
		const uint8_t* slopeField, const uint8_t* curvatureField, uint32_t width, uint32_t height);

	/**
	* 任意の u8 全体場(0.5 m 格子・w×h 行優先)を 1 層ぶんノード化する(BuildTerrainWorldDataNodes の 1 層版。
	* Flow/Occlusion/距離場/ペイント/バイオームなど全ての u8 層が同じ規則でスライス/間引きされる)。
	* 戻り値 index = node。field == nullptr なら全ノード空。
	*/
	[[nodiscard]] std::vector<std::vector<uint8_t>> BuildTerrainWorldDataNodeLayer(
		const TerrainNodeBuild& nodes, uint32_t sectorsX, uint32_t sectorsZ, uint32_t lodCount,
		const uint8_t* field, uint32_t width, uint32_t height);

	/**
	* 粗い解像度で計算した層(Flow 4 m / Occlusion 2 m / 占有 1 m)を 0.5 m 格子へ最近傍で持ち上げる。
	* out[z][x] = src[min(z / factor, sh−1)][min(x / factor, sw−1)](dw×dh 行優先。factor = 0 は 1 扱い)。
	* 粗格子は DownsampleHeightField(FlowBuild.h)の箱平均と同じブロック分割(テクセル x は block x / factor)なので
	* 往復で同じセルに戻る。
	*/
	void UpsampleNearest(
		const uint8_t* src, uint32_t srcWidth, uint32_t srcHeight, uint32_t factor,
		uint32_t dstWidth, uint32_t dstHeight, std::vector<uint8_t>& out);
}
