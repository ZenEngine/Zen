#include <ZnRenderCore/FoliageScatterGen.h>

#include <algorithm>
#include <cmath>

namespace zen
{
	namespace
	{
		constexpr float kTwoPi{ 6.28318530718f };
	}

	uint32_t FoliageHashCell(const uint32_t seed, const int32_t cx, const int32_t cz, const uint32_t salt) noexcept
	{
		uint32_t h{ seed * 0x9E3779B1u };
		h ^= static_cast<uint32_t>(cx) * 0x85EBCA77u;
		h = (h ^ (h >> 15)) * 0xC2B2AE3Du;
		h ^= static_cast<uint32_t>(cz) * 0x27D4EB2Fu;
		h = (h ^ (h >> 13)) * 0x165667B1u;
		h ^= salt * 0x2545F491u;
		h ^= h >> 16;
		return h;
	}

	float FoliageHashUnit(const uint32_t h) noexcept
	{
		return static_cast<float>(h >> 8) * (1.0f / 16777216.0f);
	}

	FoliageScatterGrid ComputeFoliageScatterGrid(const FoliageScatterParams& params) noexcept
	{
		FoliageScatterGrid grid{};
		if (params.radius <= 0.0f || params.density <= 0.0f || params.maxInstances == 0)
		{
			return grid;
		}
		grid.cellSize = std::sqrt(100.0f / params.density);
		// 生成円(カメラ追従)があれば格子はそちらで決まる(散布円より小さいのが通常。大きければ散布円で足りる)。
		const bool useGeneration{ params.generationRadius > 0.0f };
		const float gridRadius{ useGeneration ? (std::min)(params.generationRadius, params.radius) : params.radius };
		const Vector3f gridCenter{ useGeneration ? params.generationCenter : params.center };
		const int32_t half{ static_cast<int32_t>(std::ceil(gridRadius / grid.cellSize)) };
		uint32_t side{ static_cast<uint32_t>(2 * half + 1) };
		// 上限: 一辺を縮めて cellCount <= maxInstances(奇数を保つ = 中心セルを含む)。
		const uint32_t maxSide{ static_cast<uint32_t>(std::floor(std::sqrt(static_cast<double>(params.maxInstances)))) };
		if (side > maxSide)
		{
			side = maxSide == 0 ? 0u : (maxSide % 2 == 0 ? maxSide - 1 : maxSide);
		}
		grid.cellsPerSide = side;
		const int32_t clampedHalf{ static_cast<int32_t>(side) / 2 };
		grid.firstCellX = static_cast<int32_t>(std::floor(gridCenter.GetX() / grid.cellSize)) - clampedHalf;
		grid.firstCellZ = static_cast<int32_t>(std::floor(gridCenter.GetZ() / grid.cellSize)) - clampedHalf;
		return grid;
	}

	void GenerateFoliageScatter(const FoliageScatterParams& params, const ITerrainHeightSampler* sampler,
		std::vector<FoliageScatterInstance>& out, std::vector<uint32_t>* outCellIndices, const IDensitySampler* density)
	{
		out.clear();
		if (outCellIndices != nullptr)
		{
			outCellIndices->clear();
		}
		const FoliageScatterGrid grid{ ComputeFoliageScatterGrid(params) };
		if (grid.cellsPerSide == 0)
		{
			return;
		}
		const float cosSlopeLimit{ std::cos(std::clamp(params.slopeLimitDegrees, 0.0f, 90.0f) * (kTwoPi / 360.0f)) };
		const float radiusSq{ params.radius * params.radius };
		for (uint32_t cell = 0; cell < grid.CellCount(); ++cell)
		{
			const int32_t cx{ grid.firstCellX + static_cast<int32_t>(cell % grid.cellsPerSide) };
			const int32_t cz{ grid.firstCellZ + static_cast<int32_t>(cell / grid.cellsPerSide) };
			const float jx{ FoliageHashUnit(FoliageHashCell(params.seed, cx, cz, 1)) };
			const float jz{ FoliageHashUnit(FoliageHashCell(params.seed, cx, cz, 2)) };
			const float x{ (static_cast<float>(cx) + jx) * grid.cellSize };
			const float z{ (static_cast<float>(cz) + jz) * grid.cellSize };
			const float dx{ x - params.center.GetX() };
			const float dz{ z - params.center.GetZ() };
			if (dx * dx + dz * dz > radiusSq)
			{
				continue;
			}
			if (params.generationRadius > 0.0f)
			{
				const float gx{ x - params.generationCenter.GetX() };
				const float gz{ z - params.generationCenter.GetZ() };
				if (gx * gx + gz * gz > params.generationRadius * params.generationRadius)
				{
					continue; // 生成円の外(カメラから遠い)
				}
			}
			if (density != nullptr)
			{
				// 密度マップ: 採用確率 vs ハッシュ(salt 5。GPU 側 SampleDensity と同じ規則)。
				if (FoliageHashUnit(FoliageHashCell(params.seed, cx, cz, 5)) >= density->Density(x, z))
				{
					continue;
				}
			}
			float y{ params.center.GetY() };
			if (sampler != nullptr)
			{
				Vector3f normal{ 0.0f, 1.0f, 0.0f };
				if (!sampler->Sample(x, z, y, normal))
				{
					continue; // 地形外・穴
				}
				if (normal.GetY() < cosSlopeLimit)
				{
					continue; // 急斜面
				}
			}
			FoliageScatterInstance instance{};
			instance.position = Vector3f{ x, y - params.sinkDepth, z };
			instance.yawRadians = params.randomYaw ? FoliageHashUnit(FoliageHashCell(params.seed, cx, cz, 3)) * kTwoPi : 0.0f;
			const float t{ FoliageHashUnit(FoliageHashCell(params.seed, cx, cz, 4)) };
			instance.scale = params.minScale + (params.maxScale - params.minScale) * t;
			out.push_back(instance);
			if (outCellIndices != nullptr)
			{
				outCellIndices->push_back(cell);
			}
		}
	}
}
