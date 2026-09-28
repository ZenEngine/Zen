#pragma once
#include <ZnTerrainCook/WorldDataBuild.h> // TerrainWorldDataRect
#include <cstdint>
#include <vector>

/**
* WorldData の地形解析層 Relief / SunExposure の cook 純関数(Docs/Design/ProceduralLandscape.md §4.1 / §13.19)。I/O なし。
*
* - Relief(起伏)= その点の高さ − 半径 radius の正方窓の平均高さ(穴は数えない)。尾根・丘の上 = 正、谷・窪地 = 負。
*   「周りより高いか低いか」を坂の向きと無関係に取る(Slope / Curvature は隣接サンプルだけの局所量)。
*   u8 = 128 + round(clamp(relief / range, −1, 1) × 127)(Curvature と同じ中心 128 の符号付き)。
* - SunExposure(日当たり)= 1 日の太陽の弧で平均した直達光の量 0..1 = 平均(max(0, n·L) × 日向か)。
*   日向かは Occlusion と同じ水平線走査(ComputeTerrainHorizonTan)と軟帯。南向き斜面・開けた尾根ほど大きく、
*   北向き斜面・深い谷ほど小さい(Frostbite の Sun Exposure / 植生の日向・日陰の条件)。u8 = round(value × 255)。
*
* 依存範囲(§4.3「有限範囲」): 出力は半径(Relief = radius、SunExposure = scanRange + 法線の 1 サンプル)以内の高さだけに依存する。
* 差分更新 = dirty 矩形をハロ分拡張して再計算 → 全体再計算とバイト一致(TerrainCookTests Topography.* が固定)。
*
* 決定性: Relief は累積和(double)から窓の和を引き算で取る(全体 / 差分とも同じ累積和・同じ式)。SunExposure は
* サンプル 0..K−1 の順に加算・Occlusion と同じ整数歩の走査。穴(FLT_MAX)は遮蔽・平均に入れず、穴テクセル自身は中立値。
*/
namespace zen
{
	struct TerrainReliefParams final
	{
		float radiusMeters{ 32.0f }; // 比べる範囲(正方窓の半辺)
		float rangeMeters{ 8.0f };   // 量子化の幅(±range で飽和)
	};

	struct TerrainSunExposureParams final
	{
		/** 正午の太陽の方位(ラジアン。+x = 0、+z へ正回転 = OcclusionBuild と同じ)。既定 = −z(北半球で南が −z の場合は π/2 を使う等、プロジェクトの向きで決める)。 */
		float noonAzimuthRadians{ -1.5707963f };
		float noonElevationRadians{ 1.0471976f }; // 正午の仰角(60°)
		uint32_t sampleCount{ 8 };                // 日の出〜日の入りを等分した太陽の数
		float scanRangeMeters{ 64.0f };           // 日陰の走査距離(= ハロ)
		float softnessTan{ 0.05f };               // 日向 / 日陰の境の軟帯(正接)。≤ 0 = 硬い段差
	};

	// ---- 量子化(単一真実)----
	inline constexpr uint8_t kTerrainReliefZero{ 128 };
	[[nodiscard]] uint8_t QuantizeTerrainRelief(float reliefMeters, float rangeMeters) noexcept;
	[[nodiscard]] float DequantizeTerrainRelief(uint8_t v, float rangeMeters) noexcept;

	/** ハロ(テクセル)。 */
	[[nodiscard]] uint32_t TerrainReliefHaloTexels(float spacing, const TerrainReliefParams& params) noexcept;
	[[nodiscard]] uint32_t TerrainSunExposureHaloTexels(float spacing, const TerrainSunExposureParams& params) noexcept;

	/** Relief 用の累積和(高さの和と有効サンプル数。(w+1)×(h+1))。全体 / 差分とも同じものを使う。 */
	struct TerrainReliefIntegral final
	{
		uint32_t width{ 0 };
		uint32_t height{ 0 };
		std::vector<double> sum{};
		std::vector<uint32_t> count{};
	};
	void BuildTerrainReliefIntegral(const float* heights, uint32_t width, uint32_t height, TerrainReliefIntegral& out);

	/** 1 点の Relief(m)。穴は 0。 */
	[[nodiscard]] float ComputeTerrainRelief(const float* heights, const TerrainReliefIntegral& integral, float spacing,
		uint32_t x, uint32_t z, const TerrainReliefParams& params) noexcept;

	/** 1 点の SunExposure 0..1。穴は 0。 */
	[[nodiscard]] float ComputeTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainSunExposureParams& params) noexcept;

	/** 全体計算: w×h の u8。 */
	void BuildTerrainRelief(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainReliefParams& params, uint8_t* outRelief);
	void BuildTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainSunExposureParams& params, uint8_t* outExposure);

	/**
	* 差分更新: dirty(高さが変わった矩形)をハロ分拡張した領域だけを再計算して既存配列へ書く。戻り値 = 書いた矩形。
	* 結果は Build* とバイト一致する契約。Relief は累積和を呼び手が(新しい高さで)作って渡す。
	*/
	TerrainWorldDataRect UpdateTerrainRelief(const float* heights, const TerrainReliefIntegral& integral, float spacing,
		const TerrainReliefParams& params, const TerrainWorldDataRect& dirty, uint8_t* relief);
	TerrainWorldDataRect UpdateTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainSunExposureParams& params, const TerrainWorldDataRect& dirty, uint8_t* exposure);
}
