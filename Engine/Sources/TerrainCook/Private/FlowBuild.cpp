// 決定性: 全体再計算の結果を配置の dirty 判定に使うので、演算順を固定し /fp:fast を TU 単位で外す(WorldDataBuild と同じ)。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/FlowBuild.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <numbers>
#include <numeric>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline bool FlowIsHole(float h) noexcept { return h >= FLT_MAX; }

		struct FlowNeighbour final
		{
			int32_t dx;
			int32_t dz;
			float invDist;
		};
		// ヘッダの近傍順(先勝ち)。斜めは 1/√2。
		constexpr float kFlowInvSqrt2{ 1.0f / std::numbers::sqrt2_v<float> };
		constexpr FlowNeighbour kFlowNeighbours[8]{
			{ 1, 0, 1.0f }, { 1, 1, kFlowInvSqrt2 }, { 0, 1, 1.0f }, { -1, 1, kFlowInvSqrt2 },
			{ -1, 0, 1.0f }, { -1, -1, kFlowInvSqrt2 }, { 0, -1, 1.0f }, { 1, -1, kFlowInvSqrt2 },
		};
	}

	uint8_t QuantizeTerrainFlow(uint32_t accumulation, uint64_t cellCount) noexcept
	{
		if (accumulation == 0 || cellCount <= 1) return 0u;
		const float denom{ std::log2(static_cast<float>(cellCount)) };
		if (!(denom > 0.0f)) return 0u;
		const float t{ std::clamp(std::log2(static_cast<float>(accumulation)) / denom, 0.0f, 1.0f) };
		return static_cast<uint8_t>(static_cast<int32_t>(t * 255.0f + 0.5f));
	}

	float DequantizeTerrainFlow(uint8_t v, uint64_t cellCount) noexcept
	{
		if (cellCount <= 1) return 1.0f;
		return std::exp2(static_cast<float>(v) / 255.0f * std::log2(static_cast<float>(cellCount)));
	}

	void ComputeTerrainFlowDirections(const float* heights, uint32_t width, uint32_t height, std::vector<uint32_t>& outDownstream)
	{
		const size_t n{ static_cast<size_t>(width) * height };
		outDownstream.assign(n, kTerrainFlowNoDownstream);
		for (uint32_t z = 0; z < height; ++z)
		{
			for (uint32_t x = 0; x < width; ++x)
			{
				const size_t i{ static_cast<size_t>(z) * width + x };
				const float h0{ heights[i] };
				if (FlowIsHole(h0)) continue;
				float bestSlope{ 0.0f };
				uint32_t best{ kTerrainFlowNoDownstream };
				for (const FlowNeighbour& nb : kFlowNeighbours)
				{
					const int64_t nx{ static_cast<int64_t>(x) + nb.dx };
					const int64_t nz{ static_cast<int64_t>(z) + nb.dz };
					if (nx < 0 || nz < 0 || nx >= static_cast<int64_t>(width) || nz >= static_cast<int64_t>(height)) continue;
					const size_t j{ static_cast<size_t>(nz) * width + static_cast<size_t>(nx) };
					const float hn{ heights[j] };
					if (FlowIsHole(hn) || !(hn < h0)) continue; // 厳密に低い隣だけ
					const float slope{ (h0 - hn) * nb.invDist };
					if (slope > bestSlope) // 同率は先勝ち
					{
						bestSlope = slope;
						best = static_cast<uint32_t>(j);
					}
				}
				outDownstream[i] = best;
			}
		}
	}

	void ComputeTerrainFlowAccumulation(const float* heights, uint32_t width, uint32_t height, std::vector<uint32_t>& outAccumulation)
	{
		const size_t n{ static_cast<size_t>(width) * height };
		std::vector<uint32_t> downstream{};
		ComputeTerrainFlowDirections(heights, width, height, downstream);
		outAccumulation.assign(n, 0u);
		std::vector<uint32_t> order(n);
		std::iota(order.begin(), order.end(), 0u);
		// 高さ降順・同高さは index 昇順(stable_sort + 昇順 index 初期列)。穴は末尾に寄せる(処理はしない)。
		std::stable_sort(order.begin(), order.end(), [&](uint32_t a, uint32_t b) {
			const float ha{ heights[a] }, hb{ heights[b] };
			const bool holeA{ FlowIsHole(ha) }, holeB{ FlowIsHole(hb) };
			if (holeA != holeB) return !holeA;
			if (holeA) return false;
			return ha > hb;
		});
		for (const uint32_t i : order)
		{
			if (FlowIsHole(heights[i])) break;
			outAccumulation[i] += 1u; // 自分
			const uint32_t d{ downstream[i] };
			if (d != kTerrainFlowNoDownstream) outAccumulation[d] += outAccumulation[i];
		}
	}

	void BuildTerrainFlow(const float* heights, uint32_t width, uint32_t height, uint8_t* outFlow)
	{
		std::vector<uint32_t> acc{};
		ComputeTerrainFlowAccumulation(heights, width, height, acc);
		const uint64_t cells{ static_cast<uint64_t>(width) * height };
		for (size_t i = 0; i < acc.size(); ++i) outFlow[i] = QuantizeTerrainFlow(acc[i], cells);
	}

	void DownsampleHeightField(
		const float* heights, uint32_t width, uint32_t height, uint32_t factor,
		std::vector<float>& out, uint32_t& outWidth, uint32_t& outHeight)
	{
		factor = (std::max)(factor, 1u);
		outWidth = (width + factor - 1) / factor;
		outHeight = (height + factor - 1) / factor;
		out.assign(static_cast<size_t>(outWidth) * outHeight, 0.0f);
		for (uint32_t oz = 0; oz < outHeight; ++oz)
		{
			for (uint32_t ox = 0; ox < outWidth; ++ox)
			{
				const uint32_t x1{ (std::min)((ox + 1) * factor, width) };
				const uint32_t z1{ (std::min)((oz + 1) * factor, height) };
				double sum{ 0.0 };
				uint32_t count{ 0 };
				bool hole{ false };
				for (uint32_t z = oz * factor; z < z1 && !hole; ++z)
				{
					for (uint32_t x = ox * factor; x < x1; ++x)
					{
						const float h{ heights[static_cast<size_t>(z) * width + x] };
						if (FlowIsHole(h)) { hole = true; break; }
						sum += static_cast<double>(h);
						++count;
					}
				}
				out[static_cast<size_t>(oz) * outWidth + ox] = (hole || count == 0) ? FLT_MAX : static_cast<float>(sum / static_cast<double>(count));
			}
		}
	}

	void FlowChangedSectors(
		const uint8_t* before, const uint8_t* after, uint32_t width, uint32_t height,
		uint32_t sectorTexels, uint8_t threshold, std::vector<uint32_t>& outSectors)
	{
		outSectors.clear();
		if (width == 0 || height == 0) return;
		sectorTexels = (std::max)(sectorTexels, 1u);
		const uint32_t sx{ (width + sectorTexels - 1) / sectorTexels };
		const uint32_t sz{ (height + sectorTexels - 1) / sectorTexels };
		for (uint32_t j = 0; j < sz; ++j)
		{
			for (uint32_t i = 0; i < sx; ++i)
			{
				const uint32_t x1{ (std::min)((i + 1) * sectorTexels, width) };
				const uint32_t z1{ (std::min)((j + 1) * sectorTexels, height) };
				int32_t maxDiff{ 0 };
				for (uint32_t z = j * sectorTexels; z < z1; ++z)
				{
					for (uint32_t x = i * sectorTexels; x < x1; ++x)
					{
						const size_t k{ static_cast<size_t>(z) * width + x };
						maxDiff = (std::max)(maxDiff, std::abs(static_cast<int32_t>(before[k]) - static_cast<int32_t>(after[k])));
					}
				}
				if (maxDiff >= static_cast<int32_t>(threshold)) outSectors.push_back(j * sx + i);
			}
		}
	}
}
