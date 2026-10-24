// 決定性: 差分更新 == 全体更新(バイト一致)の契約。/fp:fast を TU 単位で外す(WorldDataBuild と同じ)。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/OcclusionBuild.h>
#include <ZnCore/Math/MathUtility.h> // Math::Pi(円周率の正典)
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline bool OcclIsHole(float h) noexcept { return h >= FLT_MAX; }

		[[nodiscard]] TerrainWorldDataRect OcclExpandRect(const TerrainWorldDataRect& r, uint32_t by, uint32_t width, uint32_t height) noexcept
		{
			TerrainWorldDataRect e{};
			e.x0 = r.x0 > by ? r.x0 - by : 0;
			e.z0 = r.z0 > by ? r.z0 - by : 0;
			e.x1 = (std::min)(r.x1 + by, width);
			e.z1 = (std::min)(r.z1 + by, height);
			return e;
		}

		[[nodiscard]] inline double OcclSunDirX(float azimuth) noexcept { return std::cos(static_cast<double>(azimuth)); }
		[[nodiscard]] inline double OcclSunDirZ(float azimuth) noexcept { return std::sin(static_cast<double>(azimuth)); }
	}

	uint8_t QuantizeTerrainOcclusion(float occlusion01) noexcept
	{
		const float c{ std::clamp(occlusion01, 0.0f, 1.0f) };
		return static_cast<uint8_t>(static_cast<int32_t>(c * 255.0f + 0.5f));
	}

	float DequantizeTerrainOcclusion(uint8_t v) noexcept
	{
		return static_cast<float>(v) / 255.0f;
	}

	uint32_t TerrainOcclusionHaloTexels(float spacing, float scanRangeMeters) noexcept
	{
		if (!(spacing > 0.0f) || !(scanRangeMeters > 0.0f)) return 0;
		return static_cast<uint32_t>(std::ceil(scanRangeMeters / spacing));
	}

	float ComputeTerrainHorizonTan(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, double dirX, double dirZ, float scanRangeMeters) noexcept
	{
		const float h0{ heights[static_cast<size_t>(z) * width + x] };
		if (OcclIsHole(h0)) return 0.0f;
		const uint32_t steps{ TerrainOcclusionHaloTexels(spacing, scanRangeMeters) };
		float best{ -FLT_MAX };
		for (uint32_t i = 1; i <= steps; ++i)
		{
			// 整数歩(|dx|,|dz| ≤ steps = ハロ)。同じテクセルを続けて踏んでも max なので無害。
			const int64_t dx{ std::lround(dirX * static_cast<double>(i)) };
			const int64_t dz{ std::lround(dirZ * static_cast<double>(i)) };
			const int64_t sx{ static_cast<int64_t>(x) + dx };
			const int64_t sz{ static_cast<int64_t>(z) + dz };
			if (sx < 0 || sz < 0 || sx >= static_cast<int64_t>(width) || sz >= static_cast<int64_t>(height)) break; // 単調に進むので以後も場外
			const int64_t dSq{ dx * dx + dz * dz };
			if (dSq == 0) continue;
			const float dist{ std::sqrt(static_cast<float>(dSq)) * spacing };
			if (dist > scanRangeMeters) continue; // 依存範囲を scanRange(m)で閉じる
			const float hs{ heights[static_cast<size_t>(sz) * width + static_cast<size_t>(sx)] };
			if (OcclIsHole(hs)) continue;
			const float tanH{ (hs - h0) / dist };
			if (tanH > best) best = tanH;
		}
		return best;
	}

	float ComputeTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainOcclusionParams& params) noexcept
	{
		if (params.directionCount == 0 || !(params.maxSlopeTan > 0.0f)) return 0.0f;
		if (OcclIsHole(heights[static_cast<size_t>(z) * width + x])) return 0.0f;
		float sum{ 0.0f };
		for (uint32_t k = 0; k < params.directionCount; ++k)
		{
			const double theta{ 2.0 * static_cast<double>(Math::Pi) * static_cast<double>(k) / static_cast<double>(params.directionCount) };
			const float tanH{ ComputeTerrainHorizonTan(heights, width, height, spacing, x, z, std::cos(theta), std::sin(theta), params.scanRangeMeters) };
			sum += std::clamp((std::max)(tanH, 0.0f) / params.maxSlopeTan, 0.0f, 1.0f);
		}
		return sum / static_cast<float>(params.directionCount);
	}

	float ComputeTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainIlluminationParams& params) noexcept
	{
		if (OcclIsHole(heights[static_cast<size_t>(z) * width + x])) return 0.0f;
		const float tanH{ ComputeTerrainHorizonTan(heights, width, height, spacing, x, z,
			OcclSunDirX(params.sunAzimuthRadians), OcclSunDirZ(params.sunAzimuthRadians), params.scanRangeMeters) };
		const float tanS{ std::tan(params.sunElevationRadians) };
		if (!(params.softnessTan > 0.0f)) return tanH < tanS ? 1.0f : 0.0f;
		return std::clamp(0.5f + (tanS - tanH) / params.softnessTan, 0.0f, 1.0f);
	}

	namespace
	{
		template <typename Fn>
		void OcclComputeRect(uint32_t width, const TerrainWorldDataRect& r, uint8_t* out, Fn&& fn)
		{
			for (uint32_t z = r.z0; z < r.z1; ++z)
				for (uint32_t x = r.x0; x < r.x1; ++x)
					out[static_cast<size_t>(z) * width + x] = QuantizeTerrainOcclusion(fn(x, z));
		}
	}

	void BuildTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainOcclusionParams& params, uint8_t* outOcclusion)
	{
		OcclComputeRect(width, TerrainWorldDataRect{ 0, 0, width, height }, outOcclusion,
			[&](uint32_t x, uint32_t z) { return ComputeTerrainOcclusion(heights, width, height, spacing, x, z, params); });
	}

	void BuildTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainIlluminationParams& params, uint8_t* outIllumination)
	{
		OcclComputeRect(width, TerrainWorldDataRect{ 0, 0, width, height }, outIllumination,
			[&](uint32_t x, uint32_t z) { return ComputeTerrainIllumination(heights, width, height, spacing, x, z, params); });
	}

	TerrainWorldDataRect UpdateTerrainOcclusion(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainOcclusionParams& params, const TerrainWorldDataRect& dirty, uint8_t* occlusion)
	{
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		const TerrainWorldDataRect r{ OcclExpandRect(dirty, TerrainOcclusionHaloTexels(spacing, params.scanRangeMeters), width, height) };
		OcclComputeRect(width, r, occlusion,
			[&](uint32_t x, uint32_t z) { return ComputeTerrainOcclusion(heights, width, height, spacing, x, z, params); });
		return r;
	}

	TerrainWorldDataRect UpdateTerrainIllumination(
		const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainIlluminationParams& params, const TerrainWorldDataRect& dirty, uint8_t* illumination)
	{
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		const TerrainWorldDataRect r{ OcclExpandRect(dirty, TerrainOcclusionHaloTexels(spacing, params.scanRangeMeters), width, height) };
		OcclComputeRect(width, r, illumination,
			[&](uint32_t x, uint32_t z) { return ComputeTerrainIllumination(heights, width, height, spacing, x, z, params); });
		return r;
	}
}
