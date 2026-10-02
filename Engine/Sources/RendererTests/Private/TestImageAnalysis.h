#pragma once

#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>
#include <iterator>
#include <limits>
#include <vector>

// RendererTests 共有: 局所的な描画の不具合を数える検出器。平均や PSNR に埋もれる症状(NaN・画素の欠け/ホタル・マッハバンド・
// ちらつき)を、それぞれ専用の量で数える。入力は float(8bit の最終画像は NaN が 0 や白に化け、量子化の段と傾きの折れを
// 区別できない = 中間結果を float で読み戻して渡す)。
namespace zen::test
{
	/** float の並び(RGBA 等をそのまま)の中の NaN / Inf の数。 */
	[[nodiscard]] inline uint32_t CountNonFinite(const float* values, const size_t count)
	{
		uint32_t n{ 0 };
		for (size_t i = 0; i < count; ++i)
		{
			n += std::isfinite(values[i]) ? 0u : 1u;
		}
		return n;
	}

	/** 負の値の数(放射輝度・放射照度は負にならない。SH のリンギングや差の打ち消しで出る)。tolerance 未満の負は数えない。 */
	[[nodiscard]] inline uint32_t CountNegative(const float* values, const size_t count, const float tolerance = 0.0f)
	{
		uint32_t n{ 0 };
		for (size_t i = 0; i < count; ++i)
		{
			n += values[i] < -tolerance ? 1u : 0u;
		}
		return n;
	}

	/**
	* 孤立した外れ値(画素の欠け・ホタル)の数。width × height の 1 チャンネル画像で、3×3 近傍(自分を除く 8 画素)の中央値から
	* |v − median| > absThreshold + relThreshold × |median| 外れ、かつ近傍同士はそろっている(近傍の幅 max − min が外れの
	* 半分未満)画素を数える。滑らかな領域の 1 画素の穴・突出だけを拾い、輪郭(近傍が割れている所)は数えない。端の画素は対象外。
	* NaN / Inf の画素は常に数える。
	*/
	[[nodiscard]] inline uint32_t CountIsolatedOutliers(const float* image, const uint32_t width, const uint32_t height,
		const float absThreshold, const float relThreshold)
	{
		uint32_t n{ 0 };
		for (uint32_t y = 1; y + 1 < height; ++y)
		{
			for (uint32_t x = 1; x + 1 < width; ++x)
			{
				const float v{ image[static_cast<size_t>(y) * width + x] };
				if (!std::isfinite(v))
				{
					++n; // 非有限は常に外れ値(近傍の状態に関係なく数える)
					continue;
				}
				float neighbors[8];
				uint32_t k{ 0 };
				bool neighborsFinite{ true };
				for (int32_t dy = -1; dy <= 1; ++dy)
				{
					for (int32_t dx = -1; dx <= 1; ++dx)
					{
						if (dx == 0 && dy == 0) { continue; }
						neighbors[k] = image[static_cast<size_t>(y + dy) * width + (x + dx)];
						neighborsFinite = neighborsFinite && std::isfinite(neighbors[k]);
						++k;
					}
				}
				if (!neighborsFinite)
				{
					continue; // 近傍の非有限はその画素自身で数える(NaN を含む並べ替えは未定義動作)
				}
				std::sort(std::begin(neighbors), std::end(neighbors));
				const float median{ 0.5f * (neighbors[3] + neighbors[4]) };
				const float spread{ neighbors[7] - neighbors[0] };
				const float deviation{ std::fabs(v - median) };
				if (deviation > absThreshold + relThreshold * std::fabs(median) && spread < 0.5f * deviation)
				{
					++n;
				}
			}
		}
		return n;
	}

	/** 走査線(1 次元の値の並び)の滑らかさ。 */
	struct ScanlineSmoothness final
	{
		float maxStep{ 0.0f };      // 隣同士の差の最大 |v[i+1] − v[i]|(段 = C0 の不連続)
		float meanStep{ 0.0f };     // 隣同士の差の平均(段の大きさを測る物差し)
		float maxKink{ 0.0f };      // 2 階差分の最大 |v[i+1] − 2v[i] + v[i−1]|(傾きの折れ = マッハバンド)
		uint32_t reversals{ 0 };    // 単調であるべき列で、noise を超えて向きが逆になった回数
		uint32_t nonFinite{ 0 };    // NaN / Inf の標本数(> 0 なら他の量は当てにならない = 先にこれを見る)
	};

	/** values の滑らかさを測る。direction = +1(増加すべき)/ −1(減少すべき)/ 0(単調性を見ない)。noise 以下の逆転は数えない。 */
	[[nodiscard]] inline ScanlineSmoothness MeasureScanline(const std::vector<float>& values, const int32_t direction, const float noise)
	{
		ScanlineSmoothness s{};
		for (const float v : values)
		{
			s.nonFinite += std::isfinite(v) ? 0u : 1u;
		}
		if (values.size() < 3 || s.nonFinite > 0)
		{
			return s; // NaN を含む列の段・折れは max/比較が NaN を黙って落とすので測らない
		}
		double sumStep{ 0.0 };
		for (size_t i = 0; i + 1 < values.size(); ++i)
		{
			const float step{ values[i + 1] - values[i] };
			s.maxStep = (std::max)(s.maxStep, std::fabs(step));
			sumStep += std::fabs(step);
			if (direction != 0 && static_cast<float>(direction) * step < -noise)
			{
				++s.reversals;
			}
			if (i > 0)
			{
				s.maxKink = (std::max)(s.maxKink, std::fabs(values[i + 1] - 2.0f * values[i] + values[i - 1]));
			}
		}
		s.meanStep = static_cast<float>(sumStep / static_cast<double>(values.size() - 1));
		return s;
	}

	/**
	* 同じ画素の N フレーム分(frames[f][i])の時間方向の揺れ(max − min)の最大。カメラ固定・静的シーンのちらつき検出。
	* NaN / Inf を含めば +∞(「揺れなし」と取り違えない)。
	*/
	[[nodiscard]] inline float MaxTemporalRange(const std::vector<std::vector<float>>& frames)
	{
		if (frames.empty())
		{
			return 0.0f;
		}
		float maxRange{ 0.0f };
		for (size_t i = 0; i < frames[0].size(); ++i)
		{
			float lo{ frames[0][i] };
			float hi{ frames[0][i] };
			for (const std::vector<float>& frame : frames)
			{
				if (!std::isfinite(frame[i]))
				{
					return std::numeric_limits<float>::infinity();
				}
				lo = (std::min)(lo, frame[i]);
				hi = (std::max)(hi, frame[i]);
			}
			maxRange = (std::max)(maxRange, hi - lo);
		}
		return maxRange;
	}
}
