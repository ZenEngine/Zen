// 決定性: 距離の二乗は整数で厳密に持ち、float は量子化時の sqrt/log だけ。/fp:fast を TU 単位で外す(WorldDataBuild と同じ)。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/DistanceField.h>
#include <algorithm>
#include <cmath>
#include <vector>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline uint8_t EdtQuantizeUnit(float t) noexcept
		{
			// WorldDataBuild と同じ丸め規約(+0.5 切り捨て)。
			const float c{ std::clamp(t, 0.0f, 1.0f) };
			return static_cast<uint8_t>(static_cast<int32_t>(c * 255.0f + 0.5f));
		}
	}

	uint8_t QuantizeTerrainDistance(float distanceMeters, float truncateMeters) noexcept
	{
		if (!(truncateMeters > 0.0f)) return 255u;
		const float d{ std::clamp(distanceMeters, 0.0f, truncateMeters) };
		if (d >= truncateMeters) return 255u;
		return EdtQuantizeUnit(d / truncateMeters);
	}

	float DequantizeTerrainDistance(uint8_t v, float truncateMeters) noexcept
	{
		return static_cast<float>(v) / 255.0f * truncateMeters;
	}

	uint8_t QuantizeTerrainDistanceLog(float distanceMeters, float truncateMeters) noexcept
	{
		if (!(truncateMeters > 0.0f)) return 255u;
		const float d{ std::clamp(distanceMeters, 0.0f, truncateMeters) };
		if (d >= truncateMeters) return 255u;
		return EdtQuantizeUnit(std::log2(1.0f + d) / std::log2(1.0f + truncateMeters));
	}

	float DequantizeTerrainDistanceLog(uint8_t v, float truncateMeters) noexcept
	{
		const float t{ static_cast<float>(v) / 255.0f };
		return std::exp2(t * std::log2(1.0f + truncateMeters)) - 1.0f;
	}

	uint8_t QuantizeTerrainDistanceEncoded(float distanceMeters, float truncateMeters, TerrainDistanceEncoding encoding) noexcept
	{
		return encoding == TerrainDistanceEncoding::Log
			? QuantizeTerrainDistanceLog(distanceMeters, truncateMeters)
			: QuantizeTerrainDistance(distanceMeters, truncateMeters);
	}

	float DequantizeTerrainDistanceEncoded(uint8_t v, float truncateMeters, TerrainDistanceEncoding encoding) noexcept
	{
		return encoding == TerrainDistanceEncoding::Log
			? DequantizeTerrainDistanceLog(v, truncateMeters)
			: DequantizeTerrainDistance(v, truncateMeters);
	}

	uint32_t TerrainDistanceHaloTexels(float spacingMeters, float truncateMeters) noexcept
	{
		if (!(spacingMeters > 0.0f) || !(truncateMeters > 0.0f)) return 0;
		return static_cast<uint32_t>(std::ceil(truncateMeters / spacingMeters));
	}

	namespace
	{
		/**
		* 窓 [wx0,wx1)×[wz0,wz1) の占有だけを入力に、領域 [rx0,rx1)×[rz0,rz1) の打ち切り EDT を書く。
		* 窓は領域を halo(= Rtex)以上拡張していること(窓外の種子は領域テクセルから Rtex テクセルより遠い = 打ち切り)。
		* 列方向 g = 列内の最近傍種子までの |dz|(cap = Rtex+1 で頭打ち: cap² > Rtex² なので打ち切り後の値に影響しない)、
		* 行方向 = Meijster の放物線下包絡(整数演算のみ)。
		*/
		void EdtComputeWindow(
			const uint8_t* occupancy, uint32_t width, float spacingMeters, float truncateMeters, uint32_t haloTexels,
			const TerrainWorldDataRect& window, const TerrainWorldDataRect& region, uint8_t* distance,
			TerrainDistanceEncoding encoding)
		{
			const uint32_t ww{ window.x1 - window.x0 };
			const uint32_t wh{ window.z1 - window.z0 };
			const int64_t cap{ static_cast<int64_t>(haloTexels) + 1 };
			const int64_t rSq{ static_cast<int64_t>(haloTexels) * static_cast<int64_t>(haloTexels) };

			// 列方向(窓の列 × 窓の行)。上→下、下→上の 2 回掃引。
			std::vector<int64_t> g(static_cast<size_t>(ww) * wh);
			for (uint32_t lx = 0; lx < ww; ++lx)
			{
				const uint32_t x{ window.x0 + lx };
				int64_t run{ cap };
				for (uint32_t lz = 0; lz < wh; ++lz)
				{
					const uint32_t z{ window.z0 + lz };
					run = occupancy[static_cast<size_t>(z) * width + x] != 0 ? 0 : (std::min)(run + 1, cap);
					g[static_cast<size_t>(lz) * ww + lx] = run;
				}
				run = cap;
				for (uint32_t lz = wh; lz-- > 0;)
				{
					const uint32_t z{ window.z0 + lz };
					run = occupancy[static_cast<size_t>(z) * width + x] != 0 ? 0 : (std::min)(run + 1, cap);
					int64_t& gv{ g[static_cast<size_t>(lz) * ww + lx] };
					gv = (std::min)(gv, run);
				}
			}

			// 行方向(領域の行だけ。窓の列全体を入力にする)。
			std::vector<int64_t> s(ww), t(ww);
			const auto f{ [&](int64_t x, int64_t i, const int64_t* row) noexcept -> int64_t {
				const int64_t dx{ x - i };
				return dx * dx + row[i] * row[i];
			} };
			for (uint32_t z = region.z0; z < region.z1; ++z)
			{
				const int64_t* row{ g.data() + static_cast<size_t>(z - window.z0) * ww };
				int64_t q{ 0 };
				s[0] = 0;
				t[0] = 0;
				for (int64_t u = 1; u < static_cast<int64_t>(ww); ++u)
				{
					while (q >= 0 && f(t[static_cast<size_t>(q)], s[static_cast<size_t>(q)], row) > f(t[static_cast<size_t>(q)], u, row)) --q;
					if (q < 0)
					{
						q = 0;
						s[0] = u;
					}
					else
					{
						// Sep(i, u) = (u² − i² + g(u)² − g(i)²) div 2(u − i)。while 通過後は分子 ≥ 0 なので切り捨て = floor。
						const int64_t i{ s[static_cast<size_t>(q)] };
						const int64_t num{ u * u - i * i + row[u] * row[u] - row[i] * row[i] };
						const int64_t w{ 1 + num / (2 * (u - i)) };
						if (w < static_cast<int64_t>(ww))
						{
							++q;
							s[static_cast<size_t>(q)] = u;
							t[static_cast<size_t>(q)] = w;
						}
					}
				}
				for (int64_t u = static_cast<int64_t>(ww) - 1; u >= 0; --u)
				{
					const uint32_t x{ window.x0 + static_cast<uint32_t>(u) };
					if (x >= region.x0 && x < region.x1)
					{
						const int64_t dSq{ (std::min)(f(u, s[static_cast<size_t>(q)], row), rSq) };
						// 整数の平方根を float で 1 回だけ取る(dSq ≤ Rtex² なので精度は十分)。
						const float d{ std::sqrt(static_cast<float>(dSq)) * spacingMeters };
						distance[static_cast<size_t>(z) * width + x] = QuantizeTerrainDistanceEncoded(d, truncateMeters, encoding);
					}
					if (u == t[static_cast<size_t>(q)]) --q;
				}
			}
		}

		void EdtFillDegenerate(const uint8_t* occupancy, uint32_t width, const TerrainWorldDataRect& region, uint8_t* distance)
		{
			for (uint32_t z = region.z0; z < region.z1; ++z)
				for (uint32_t x = region.x0; x < region.x1; ++x)
				{
					const size_t i{ static_cast<size_t>(z) * width + x };
					distance[i] = occupancy[i] != 0 ? 0u : 255u;
				}
		}
	}

	TerrainWorldDataRect UpdateTruncatedEdt(
		const uint8_t* occupancy, uint32_t width, uint32_t height, float spacingMeters, float truncateMeters,
		const TerrainWorldDataRect& dirty, uint8_t* distance, TerrainDistanceEncoding encoding)
	{
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		const uint32_t halo{ TerrainDistanceHaloTexels(spacingMeters, truncateMeters) };
		const auto expand{ [&](const TerrainWorldDataRect& r, uint32_t by) noexcept {
			TerrainWorldDataRect e{};
			e.x0 = r.x0 > by ? r.x0 - by : 0;
			e.z0 = r.z0 > by ? r.z0 - by : 0;
			e.x1 = (std::min)(r.x1 + by, width);
			e.z1 = (std::min)(r.z1 + by, height);
			return e;
		} };
		const TerrainWorldDataRect region{ expand(dirty, halo) };
		if (region.Empty()) return TerrainWorldDataRect{};
		if (halo == 0)
		{
			EdtFillDegenerate(occupancy, width, region, distance);
			return region;
		}
		const TerrainWorldDataRect window{ expand(region, halo) };
		EdtComputeWindow(occupancy, width, spacingMeters, truncateMeters, halo, window, region, distance, encoding);
		return region;
	}

	void BuildTruncatedEdt(
		const uint8_t* occupancy, uint32_t width, uint32_t height, float spacingMeters, float truncateMeters,
		uint8_t* outDistance, TerrainDistanceEncoding encoding)
	{
		// 全体 = 場全体を dirty とした差分更新(同じ経路 = 一致は構造的)。
		UpdateTruncatedEdt(occupancy, width, height, spacingMeters, truncateMeters,
			TerrainWorldDataRect{ 0, 0, width, height }, outDistance, encoding);
	}
}
