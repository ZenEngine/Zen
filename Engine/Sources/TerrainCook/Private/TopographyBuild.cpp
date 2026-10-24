// 決定性: 差分更新 == 全体更新(バイト一致)の契約。/fp:fast を TU 単位で外す(WorldDataBuild / OcclusionBuild と同じ)。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/TopographyBuild.h>
#include <ZnTerrainCook/OcclusionBuild.h> // ComputeTerrainHorizonTan / TerrainOcclusionHaloTexels / QuantizeTerrainOcclusion
#include <ZnCore/Math/MathUtility.h>      // Math::Pi
#include <algorithm>
#include <cfloat>
#include <cmath>

namespace zen
{
	namespace
	{
		[[nodiscard]] inline bool TopoIsHole(float h) noexcept { return h >= FLT_MAX; }

		[[nodiscard]] TerrainWorldDataRect TopoExpandRect(const TerrainWorldDataRect& r, uint32_t by, uint32_t width, uint32_t height) noexcept
		{
			TerrainWorldDataRect e{};
			e.x0 = r.x0 > by ? r.x0 - by : 0;
			e.z0 = r.z0 > by ? r.z0 - by : 0;
			e.x1 = (std::min)(r.x1 + by, width);
			e.z1 = (std::min)(r.z1 + by, height);
			return e;
		}

		template <typename Fn>
		void TopoComputeRect(uint32_t width, const TerrainWorldDataRect& r, uint8_t* out, Fn&& fn)
		{
			for (uint32_t z = r.z0; z < r.z1; ++z)
				for (uint32_t x = r.x0; x < r.x1; ++x)
					out[static_cast<size_t>(z) * width + x] = fn(x, z);
		}

		/** 隣接サンプルの高さ(場外 = 端へ clamp、穴 = 中心の値)。 */
		[[nodiscard]] inline float TopoNeighbor(const float* heights, uint32_t width, uint32_t height, int64_t x, int64_t z, float center) noexcept
		{
			x = std::clamp<int64_t>(x, 0, static_cast<int64_t>(width) - 1);
			z = std::clamp<int64_t>(z, 0, static_cast<int64_t>(height) - 1);
			const float h{ heights[static_cast<size_t>(z) * width + static_cast<size_t>(x)] };
			return TopoIsHole(h) ? center : h;
		}
	}

	uint8_t QuantizeTerrainRelief(float reliefMeters, float rangeMeters) noexcept
	{
		if (!(rangeMeters > 0.0f)) return kTerrainReliefZero;
		const float n{ std::clamp(reliefMeters / rangeMeters, -1.0f, 1.0f) };
		// +0.5 して切り捨て(負側も対称にするため符号で分ける。偶数丸めに依存しない)。
		const float scaled{ n * 127.0f };
		const int32_t q{ scaled >= 0.0f ? static_cast<int32_t>(scaled + 0.5f) : -static_cast<int32_t>(-scaled + 0.5f) };
		return static_cast<uint8_t>(static_cast<int32_t>(kTerrainReliefZero) + q);
	}

	float DequantizeTerrainRelief(uint8_t v, float rangeMeters) noexcept
	{
		return (static_cast<float>(static_cast<int32_t>(v) - static_cast<int32_t>(kTerrainReliefZero)) / 127.0f) * rangeMeters;
	}

	uint32_t TerrainReliefHaloTexels(float spacing, const TerrainReliefParams& params) noexcept
	{
		if (!(spacing > 0.0f) || !(params.radiusMeters > 0.0f)) return 0;
		return static_cast<uint32_t>(std::ceil(params.radiusMeters / spacing));
	}

	uint32_t TerrainSunExposureHaloTexels(float spacing, const TerrainSunExposureParams& params) noexcept
	{
		return TerrainOcclusionHaloTexels(spacing, params.scanRangeMeters) + 1; // + 法線の中央差分
	}

	void BuildTerrainReliefIntegral(const float* heights, uint32_t width, uint32_t height, TerrainReliefIntegral& out)
	{
		out.width = width;
		out.height = height;
		const size_t stride{ static_cast<size_t>(width) + 1 };
		out.sum.assign(stride * (static_cast<size_t>(height) + 1), 0.0);
		out.count.assign(stride * (static_cast<size_t>(height) + 1), 0);
		for (uint32_t z = 0; z < height; ++z)
		{
			double rowSum{ 0.0 };
			uint32_t rowCount{ 0 };
			for (uint32_t x = 0; x < width; ++x)
			{
				const float h{ heights[static_cast<size_t>(z) * width + x] };
				if (!TopoIsHole(h))
				{
					rowSum += static_cast<double>(h);
					++rowCount;
				}
				const size_t i{ (static_cast<size_t>(z) + 1) * stride + x + 1 };
				out.sum[i] = out.sum[i - stride] + rowSum;
				out.count[i] = out.count[i - stride] + rowCount;
			}
		}
	}

	float ComputeTerrainRelief(const float* heights, const TerrainReliefIntegral& integral, float spacing,
		uint32_t x, uint32_t z, const TerrainReliefParams& params) noexcept
	{
		const uint32_t width{ integral.width }, height{ integral.height };
		const float h0{ heights[static_cast<size_t>(z) * width + x] };
		if (TopoIsHole(h0)) return 0.0f;
		const uint32_t r{ TerrainReliefHaloTexels(spacing, params) };
		const uint32_t x0{ x > r ? x - r : 0 }, z0{ z > r ? z - r : 0 };
		const uint32_t x1{ (std::min)(x + r + 1, width) }, z1{ (std::min)(z + r + 1, height) };
		const size_t stride{ static_cast<size_t>(width) + 1 };
		const auto at{ [&](uint32_t xx, uint32_t zz) { return static_cast<size_t>(zz) * stride + xx; } };
		const double sum{ integral.sum[at(x1, z1)] - integral.sum[at(x0, z1)] - integral.sum[at(x1, z0)] + integral.sum[at(x0, z0)] };
		const int64_t count{ static_cast<int64_t>(integral.count[at(x1, z1)]) - integral.count[at(x0, z1)] - integral.count[at(x1, z0)] + integral.count[at(x0, z0)] };
		if (count <= 0) return 0.0f;
		return static_cast<float>(static_cast<double>(h0) - sum / static_cast<double>(count));
	}

	float ComputeTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		uint32_t x, uint32_t z, const TerrainSunExposureParams& params) noexcept
	{
		const float h0{ heights[static_cast<size_t>(z) * width + x] };
		if (TopoIsHole(h0) || params.sampleCount == 0 || !(spacing > 0.0f)) return 0.0f;
		// 法線(中央差分。場外 = clamp、穴 = 中心の高さ)。n = normalize(−∂h/∂x, 1, −∂h/∂z)。
		const int64_t ix{ x }, iz{ z };
		const float dhdx{ (TopoNeighbor(heights, width, height, ix + 1, iz, h0) - TopoNeighbor(heights, width, height, ix - 1, iz, h0)) / (2.0f * spacing) };
		const float dhdz{ (TopoNeighbor(heights, width, height, ix, iz + 1, h0) - TopoNeighbor(heights, width, height, ix, iz - 1, h0)) / (2.0f * spacing) };
		const float invLen{ 1.0f / std::sqrt(dhdx * dhdx + 1.0f + dhdz * dhdz) };
		const float nx{ -dhdx * invLen }, ny{ invLen }, nz{ -dhdz * invLen };

		float sum{ 0.0f };
		for (uint32_t k = 0; k < params.sampleCount; ++k)
		{
			// 日の出(−π/2)〜日の入り(+π/2)を等分した時角 t。方位 = 正午の方位 + t、仰角 = 正午の仰角 × cos t(両端で地平線)。
			const double t{ -0.5 * static_cast<double>(Math::Pi) + static_cast<double>(Math::Pi) * (static_cast<double>(k) + 0.5) / static_cast<double>(params.sampleCount) };
			const double azimuth{ static_cast<double>(params.noonAzimuthRadians) + t };
			const float elevation{ static_cast<float>(static_cast<double>(params.noonElevationRadians) * std::cos(t)) };
			if (!(elevation > 0.0f)) continue;
			const double dirX{ std::cos(azimuth) }, dirZ{ std::sin(azimuth) };
			const float cosE{ std::cos(elevation) }, sinE{ std::sin(elevation) };
			const float lambert{ nx * cosE * static_cast<float>(dirX) + ny * sinE + nz * cosE * static_cast<float>(dirZ) };
			if (!(lambert > 0.0f)) continue;
			const float tanH{ ComputeTerrainHorizonTan(heights, width, height, spacing, x, z, dirX, dirZ, params.scanRangeMeters) };
			const float tanS{ std::tan(elevation) };
			float lit{};
			if (!(params.softnessTan > 0.0f)) lit = tanH < tanS ? 1.0f : 0.0f;
			else lit = std::clamp(0.5f + (tanS - tanH) / params.softnessTan, 0.0f, 1.0f);
			sum += lambert * lit;
		}
		return std::clamp(sum / static_cast<float>(params.sampleCount), 0.0f, 1.0f);
	}

	void BuildTerrainRelief(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainReliefParams& params, uint8_t* outRelief)
	{
		TerrainReliefIntegral integral{};
		BuildTerrainReliefIntegral(heights, width, height, integral);
		TopoComputeRect(width, TerrainWorldDataRect{ 0, 0, width, height }, outRelief, [&](uint32_t x, uint32_t z) {
			return QuantizeTerrainRelief(ComputeTerrainRelief(heights, integral, spacing, x, z, params), params.rangeMeters); });
	}

	void BuildTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainSunExposureParams& params, uint8_t* outExposure)
	{
		TopoComputeRect(width, TerrainWorldDataRect{ 0, 0, width, height }, outExposure, [&](uint32_t x, uint32_t z) {
			return QuantizeTerrainOcclusion(ComputeTerrainSunExposure(heights, width, height, spacing, x, z, params)); });
	}

	TerrainWorldDataRect UpdateTerrainRelief(const float* heights, const TerrainReliefIntegral& integral, float spacing,
		const TerrainReliefParams& params, const TerrainWorldDataRect& dirty, uint8_t* relief)
	{
		const uint32_t width{ integral.width }, height{ integral.height };
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		const TerrainWorldDataRect r{ TopoExpandRect(dirty, TerrainReliefHaloTexels(spacing, params), width, height) };
		TopoComputeRect(width, r, relief, [&](uint32_t x, uint32_t z) {
			return QuantizeTerrainRelief(ComputeTerrainRelief(heights, integral, spacing, x, z, params), params.rangeMeters); });
		return r;
	}

	TerrainWorldDataRect UpdateTerrainSunExposure(const float* heights, uint32_t width, uint32_t height, float spacing,
		const TerrainSunExposureParams& params, const TerrainWorldDataRect& dirty, uint8_t* exposure)
	{
		if (dirty.Empty() || width == 0 || height == 0) return TerrainWorldDataRect{};
		const TerrainWorldDataRect r{ TopoExpandRect(dirty, TerrainSunExposureHaloTexels(spacing, params), width, height) };
		TopoComputeRect(width, r, exposure, [&](uint32_t x, uint32_t z) {
			return QuantizeTerrainOcclusion(ComputeTerrainSunExposure(heights, width, height, spacing, x, z, params)); });
		return r;
	}
}
