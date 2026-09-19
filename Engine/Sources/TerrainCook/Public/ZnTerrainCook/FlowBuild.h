#pragma once
#include <cstdint>
#include <vector>

/**
* WorldData Flow 層(D8 累積流量 → log)の cook 純関数(Docs/Design/ProceduralLandscape.md §4.1 / §4.3)。I/O なし。
*
* 依存範囲は**大域**(§4.3): 差分更新関数は提供しない。cooker は粗い解像度(4 m = 0.5 m 場を factor 8 で箱平均)で
* マップ全体を再計算し、FlowChangedSectors で閾値以上変わったセクタだけを下流(配置)の dirty にする。
*
* D8: 8 近傍のうち「落差 / 距離」が最大の下り(厳密に低い)を下流にする。同率は近傍順の**先勝ち**:
*   0:(+1,0) 1:(+1,+1) 2:(0,+1) 3:(−1,+1) 4:(−1,0) 5:(−1,−1) 6:(0,−1) 7:(+1,−1)(斜めの距離 = √2)。
* 窪地・平坦(低い隣が無い)・穴(FLT_MAX)は下流なし。穴は上流にも数えない(累積 0、出力 0)。
* 累積 = 上流セル数 + 1。高さ降順(同高さは index 昇順)に処理する = 決定的。
*/
namespace zen
{
	// ---- 量子化(単一真実)----
	/** u8 = round(log2(acc) / log2(cellCount) × 255)(acc ≥ 1)。cellCount ≤ 1 や acc = 0 は 0。 */
	[[nodiscard]] uint8_t QuantizeTerrainFlow(uint32_t accumulation, uint64_t cellCount) noexcept;
	[[nodiscard]] float DequantizeTerrainFlow(uint8_t v, uint64_t cellCount) noexcept;

	/** 各セルの D8 下流 index(無ければ UINT32_MAX)。 */
	inline constexpr uint32_t kTerrainFlowNoDownstream{ 0xFFFFFFFFu };
	void ComputeTerrainFlowDirections(const float* heights, uint32_t width, uint32_t height, std::vector<uint32_t>& outDownstream);

	/** 累積流量(上流セル数 + 1。穴は 0)。 */
	void ComputeTerrainFlowAccumulation(const float* heights, uint32_t width, uint32_t height, std::vector<uint32_t>& outAccumulation);

	/** 全体計算: w×h の u8(QuantizeTerrainFlow(acc, w×h))。 */
	void BuildTerrainFlow(const float* heights, uint32_t width, uint32_t height, uint8_t* outFlow);

	/**
	* 高さ場の factor:1 箱平均(端数ブロックは場内の分だけを平均)。ブロック内に穴が 1 つでもあれば穴(FLT_MAX)。
	* ow = ceil(w / factor), oh = ceil(h / factor)。factor = 0 は 1 扱い。
	*/
	void DownsampleHeightField(
		const float* heights, uint32_t width, uint32_t height, uint32_t factor,
		std::vector<float>& out, uint32_t& outWidth, uint32_t& outHeight);

	/**
	* before/after(w×h の u8 Flow)をセクタ格子(sectorTexels 角、端数セクタあり)で比べ、
	* 最大絶対差 ≥ threshold のセクタ index(= sz × ceil(w / sectorTexels) + sx)を昇順で返す(§4.3 大域規則)。
	* threshold = 0 は全セクタ。
	*/
	void FlowChangedSectors(
		const uint8_t* before, const uint8_t* after, uint32_t width, uint32_t height,
		uint32_t sectorTexels, uint8_t threshold, std::vector<uint32_t>& outSectors);
}
