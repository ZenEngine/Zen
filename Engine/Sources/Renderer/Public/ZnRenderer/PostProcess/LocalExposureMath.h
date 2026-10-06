#pragma once
#include <ZnRenderer/PostProcess/LocalExposureParams.h>
#include <algorithm>
#include <cmath>
#include <cstdint>

/**
* ローカル露出の式の CPU 実装(シェーダ ZnShaders/PostProcess/LocalExposure.slang と同じ式。テストの基準と定数の充填に使う)。
* 設計: Docs/Design/LocalExposureImplementationPlan.md D1〜D3。
*
* 量はすべて「ピボット相対の log2 輝度」(EV)で扱う:
*   r = log2(Y) - p   画素
*   b                 base(r の低周波成分。輪郭を保つグリッドの slice と広域の平滑化の混合)
*   F(b)              base の写像(暗い側の傾き s・明るい側の傾き h を幅 ±w で滑らかにつなぐ)
*   deltaEV = strength * clamp(F(b) - b, -maxDarkenEV, +maxBrightenEV)
* detail(r - b)は変えないので、画素の補正量は base だけで決まる。
*/
namespace zen::localexposure
{
	/** 扱う相対 log 輝度の範囲(±EV)。これより外は端へ寄せる。 */
	inline constexpr float kRangeEv{ 16.0f };
	/** 傾きの遷移の半幅(EV)。 */
	inline constexpr float kTransitionEv{ 1.0f };

	/** グリッドの輝度軸のビン数(-kRangeEv 〜 +kRangeEv を 1 EV 刻み)。 */
	inline constexpr uint32_t kLuminanceBins{ 33 };
	/** グリッドの 1 タイルの辺(内部解像度の画素)。 */
	inline constexpr uint32_t kTilePixels{ 32 };
	/** 集計の固定小数点: 値 v = round((r + kRangeEv) * kValueScale)、隣接 2 ビンの重み q0 + q1 = kWeightScale。 */
	inline constexpr uint32_t kValueScale{ 256 };
	inline constexpr uint32_t kWeightScale{ 64 };
	/** 値の最大(r = +kRangeEv)。 */
	inline constexpr uint32_t kMaxEncodedValue{ static_cast<uint32_t>(2.0f * kRangeEv) * kValueScale };

	// 1 タイルの全画素が同じビンへ最大値で入っても uint32 に収まること(Σ q·v)。
	static_assert(static_cast<uint64_t>(kWeightScale) * kMaxEncodedValue * kTilePixels * kTilePixels <= 0xFFFFFFFFull);
	static_assert(kLuminanceBins == static_cast<uint32_t>(2.0f * kRangeEv) + 1);

	// ---- グリッドのバッファ形式(シェーダ ZnShaders.PostProcess.LocalExposure と同じ。集計 = uint、平滑化後 = float)。
	//      セル (x, y, z): { Σ 重み × 値, Σ 重み }、その後ろにタイル (x, y): { Σ 値, 画素数 }(広域 base 用)。各 8 バイト。 ----
	inline constexpr uint32_t kEntryBytes{ 8 };

	/** 1 軸のタイル数(端のタイルは画面からはみ出してよい)。 */
	[[nodiscard]] constexpr uint32_t GridDimension(const uint32_t pixels) noexcept
	{
		return (pixels + kTilePixels - 1) / kTilePixels;
	}
	[[nodiscard]] constexpr uint32_t CellOffsetBytes(const uint32_t tileX, const uint32_t tileY, const uint32_t bin,
		const uint32_t gridWidth) noexcept
	{
		return ((tileY * gridWidth + tileX) * kLuminanceBins + bin) * kEntryBytes;
	}
	[[nodiscard]] constexpr uint32_t TileOffsetBytes(const uint32_t tileX, const uint32_t tileY, const uint32_t gridWidth,
		const uint32_t gridHeight) noexcept
	{
		return (gridWidth * gridHeight * kLuminanceBins + tileY * gridWidth + tileX) * kEntryBytes;
	}
	[[nodiscard]] constexpr uint32_t GridBufferBytes(const uint32_t gridWidth, const uint32_t gridHeight) noexcept
	{
		return gridWidth * gridHeight * (kLuminanceBins + 1) * kEntryBytes;
	}

	/** 相対 log 輝度 → 固定小数点の値(0 〜 kMaxEncodedValue)。 */
	[[nodiscard]] inline uint32_t EncodeValue(const float relativeLogLuminance) noexcept
	{
		return static_cast<uint32_t>((relativeLogLuminance + kRangeEv) * static_cast<float>(kValueScale) + 0.5f);
	}

	/** 値を隣接 2 ビンへ分ける(整数。lowerWeight + upperWeight = kWeightScale。上側のビン = lowerBin + 1)。 */
	struct BinSplit final
	{
		uint32_t lowerBin{ 0 };
		uint32_t lowerWeight{ 0 };
		uint32_t upperWeight{ 0 };
	};
	[[nodiscard]] constexpr BinSplit SplitIntoBins(const uint32_t value) noexcept
	{
		BinSplit split{};
		const uint32_t wholeBin{ value / kValueScale };
		split.lowerBin = wholeBin < kLuminanceBins - 2 ? wholeBin : kLuminanceBins - 2;
		const uint32_t fraction{ value - split.lowerBin * kValueScale };
		split.upperWeight = (fraction * kWeightScale + kValueScale / 2) / kValueScale;
		split.lowerWeight = kWeightScale - split.upperWeight;
		return split;
	}

	/** バッファのエントリ { Σ 重み × 値, Σ 重み } → 相対 log 輝度(重みが正であること)。 */
	[[nodiscard]] inline float DecodeEntry(const float weightedValueSum, const float weightSum) noexcept
	{
		return weightedValueSum / (static_cast<float>(kValueScale) * weightSum) - kRangeEv;
	}

	/**
	* ピボット = いまの全体露出が「中間」とみなすシーン輝度の log2(露出補正を除く)。
	* exposure は表示に実際に掛ける線形倍率(補正込み)。補正 EV を足し戻すので、補正を変えても局所の補正量は変わらない。
	*/
	[[nodiscard]] inline float Pivot(const float middleGray, const float exposure, const float compensationEV) noexcept
	{
		return std::log2(middleGray) - std::log2(exposure) + compensationEV;
	}

	/** 画素のピボット相対 log 輝度(範囲へ寄せる)。luminance は正であること。 */
	[[nodiscard]] inline float RelativeLogLuminance(const float luminance, const float pivot) noexcept
	{
		return std::clamp(std::log2(luminance) - pivot, -kRangeEv, kRangeEv);
	}

	/** smoothstep(-w, w, x) の x についての積分(I(0) = 0)。x <= -w で定数、x >= w で傾き 1。 */
	[[nodiscard]] inline float SlopeIntegral(const float x) noexcept
	{
		constexpr float w{ kTransitionEv };
		if (x <= -w) { return -3.0f * w / 16.0f; }
		if (x >= w) { return x - 3.0f * w / 16.0f; }
		const float t{ (x + w) / (2.0f * w) };
		return w * (2.0f * t * t * t - t * t * t * t - 3.0f / 16.0f);
	}

	/** base の写像 F。F(0) = 0、F'(b) = lerp(s, h, smoothstep(-w, w, b))(s, h ∈ [0, 1] なら単調)。 */
	[[nodiscard]] inline float BaseCurve(const float base, const float shadowContrast, const float highlightContrast) noexcept
	{
		return shadowContrast * base + (highlightContrast - shadowContrast) * SlopeIntegral(base);
	}

	/** base(ピボット相対)から画素の補正量(EV)。params は Sanitized() 済みであること。 */
	[[nodiscard]] inline float DeltaEv(const float base, const LocalExposureParams& params) noexcept
	{
		const float shift{ BaseCurve(base, params.shadowContrast, params.highlightContrast) - base };
		return params.strength * std::clamp(shift, -params.maxDarkenEV, params.maxBrightenEV);
	}

	/**
	* 輪郭を保つ base と広域 base の混合。重みが無い(その場所に統計が無い)base は使わない:
	* edge が空なら soft、soft も空なら「補正しない」を返す(hasBase = false)。
	*/
	struct BaseSample final
	{
		float base{ 0.0f };
		bool hasBase{ false };
	};
	[[nodiscard]] inline BaseSample MixBase(const float edgeBase, const float edgeWeight, const float softBase, const float softWeight,
		const float softMix) noexcept
	{
		constexpr float kMinWeight{ 1.0e-6f };
		const bool hasEdge{ edgeWeight > kMinWeight };
		const bool hasSoft{ softWeight > kMinWeight };
		if (!hasSoft && !hasEdge) { return {}; }
		if (!hasEdge) { return { softBase, true }; }
		if (!hasSoft) { return { edgeBase, true }; }
		return { edgeBase + (softBase - edgeBase) * softMix, true };
	}

	/**
	* 平滑化後のグリッド(GridBufferBytes ぶんの float 列)を、画素の位置(uv)と相対 log 輝度で読む。シェーダの LocalExposureSampleBase と同じ:
	* タイル座標 = uv × (グリッドを作った画像の寸法 / 32) - 0.5、3 軸の線形補間、端はセルの中心へ寄せる。
	*/
	[[nodiscard]] inline BaseSample SampleBase(const float* grid, const uint32_t gridWidth, const uint32_t gridHeight,
		const float tilesPerUvX, const float tilesPerUvY, const float u, const float v, const float relativeLogLuminance,
		const float softMix) noexcept
	{
		const auto clampTile = [](const float coordinate, const uint32_t count) noexcept
		{
			const float last{ static_cast<float>(count - 1) };
			return static_cast<uint32_t>(coordinate < 0.0f ? 0.0f : (coordinate > last ? last : coordinate));
		};
		const float tileX{ u * tilesPerUvX - 0.5f };
		const float tileY{ v * tilesPerUvY - 0.5f };
		const float floorX{ std::floor(tileX) };
		const float floorY{ std::floor(tileY) };
		const float fractionX{ tileX - floorX };
		const float fractionY{ tileY - floorY };
		const uint32_t tileXs[2]{ clampTile(floorX, gridWidth), clampTile(floorX + 1.0f, gridWidth) };
		const uint32_t tileYs[2]{ clampTile(floorY, gridHeight), clampTile(floorY + 1.0f, gridHeight) };

		const float binCoordinate{ relativeLogLuminance + kRangeEv };
		const float maxLowerBin{ static_cast<float>(kLuminanceBins - 2) };
		const float binFloor{ std::floor(binCoordinate) < maxLowerBin ? std::floor(binCoordinate) : maxLowerBin };
		const float binFraction{ binCoordinate - binFloor };
		const uint32_t bin0{ static_cast<uint32_t>(binFloor) };

		float edgeSum{ 0.0f };
		float edgeWeight{ 0.0f };
		float softSum{ 0.0f };
		float softWeight{ 0.0f };
		for (uint32_t corner{ 0 }; corner < 4; ++corner)
		{
			const uint32_t tx{ tileXs[corner & 1u] };
			const uint32_t ty{ tileYs[(corner >> 1) & 1u] };
			const float weight{ ((corner & 1u) != 0 ? fractionX : 1.0f - fractionX) * ((corner & 2u) != 0 ? fractionY : 1.0f - fractionY) };
			const float* const lower{ grid + CellOffsetBytes(tx, ty, bin0, gridWidth) / 4 };
			const float* const upper{ grid + CellOffsetBytes(tx, ty, bin0 + 1, gridWidth) / 4 };
			edgeSum += (lower[0] + (upper[0] - lower[0]) * binFraction) * weight;
			edgeWeight += (lower[1] + (upper[1] - lower[1]) * binFraction) * weight;
			const float* const tile{ grid + TileOffsetBytes(tx, ty, gridWidth, gridHeight) / 4 };
			softSum += tile[0] * weight;
			softWeight += tile[1] * weight;
		}
		constexpr float kMinWeight{ 1.0e-6f };
		const float edgeBase{ edgeWeight > kMinWeight ? DecodeEntry(edgeSum, edgeWeight) : 0.0f };
		const float softBase{ softWeight > kMinWeight ? DecodeEntry(softSum, softWeight) : 0.0f };
		return MixBase(edgeBase, edgeWeight, softBase, softWeight, softMix);
	}
}
