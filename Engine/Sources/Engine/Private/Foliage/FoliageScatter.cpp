#include <ZnEngine/Foliage/FoliageScatter.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnTerrainCook/TerrainProduct.h>

#include <algorithm>
#include <cfloat>
#include <cmath>

namespace zen
{
	TerrainHeightSampler::TerrainHeightSampler(const ResTerrain& terrain, const Vector3f& terrainTranslation)
		: _terrain{ terrain }
		, _translation{ terrainTranslation }
	{
		const TerrainProduct* product{ terrain.Product() };
		if (product == nullptr || terrain.PhysicsHeights().empty())
		{
			return;
		}
		_sectorsX = product->sectorsX;
		_sectorsZ = product->sectorsZ;
		_spacing = product->sampleSpacing;
		_originX = product->originX;
		_originY = product->originY;
		_originZ = product->originZ;
		_sectorOrdinal.assign(static_cast<size_t>(_sectorsX) * _sectorsZ, -1);
		int32_t ordinal{ 0 };
		for (const TerrainNodeRecord& record : terrain.Nodes())
		{
			if (record.lod != 0)
			{
				continue;
			}
			if (record.gridX >= 0 && record.gridZ >= 0
				&& static_cast<uint32_t>(record.gridX) < _sectorsX && static_cast<uint32_t>(record.gridZ) < _sectorsZ)
			{
				_sectorOrdinal[static_cast<size_t>(record.gridZ) * _sectorsX + static_cast<size_t>(record.gridX)] = ordinal;
			}
			++ordinal;
		}
		_valid = ordinal > 0;
	}

	bool TerrainHeightSampler::Height(const float x, const float z, float& outY) const
	{
		if (!_valid)
		{
			return false;
		}
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		constexpr size_t kSamples{ static_cast<size_t>(n) * n };
		const float fx{ (x - _translation.GetX() - _originX) / _spacing };
		const float fz{ (z - _translation.GetZ() - _originZ) / _spacing };
		if (fx < 0.0f || fz < 0.0f)
		{
			return false;
		}
		const float sectorSpan{ static_cast<float>(kTerrainQuadsPerNode) };
		const uint32_t sectorX{ static_cast<uint32_t>(fx / sectorSpan) };
		const uint32_t sectorZ{ static_cast<uint32_t>(fz / sectorSpan) };
		if (sectorX >= _sectorsX || sectorZ >= _sectorsZ)
		{
			return false;
		}
		const int32_t ordinal{ _sectorOrdinal[static_cast<size_t>(sectorZ) * _sectorsX + sectorX] };
		const Span<const float> heights{ _terrain.PhysicsHeights() };
		if (ordinal < 0 || (static_cast<size_t>(ordinal) + 1) * kSamples > heights.size())
		{
			return false;
		}
		const float* sector{ heights.data() + static_cast<size_t>(ordinal) * kSamples };
		const float lx{ fx - static_cast<float>(sectorX) * sectorSpan };
		const float lz{ fz - static_cast<float>(sectorZ) * sectorSpan };
		const uint32_t i0{ std::min(static_cast<uint32_t>(lx), n - 2u) };
		const uint32_t j0{ std::min(static_cast<uint32_t>(lz), n - 2u) };
		const float tx{ std::clamp(lx - static_cast<float>(i0), 0.0f, 1.0f) };
		const float tz{ std::clamp(lz - static_cast<float>(j0), 0.0f, 1.0f) };
		const float h00{ sector[j0 * n + i0] }, h10{ sector[j0 * n + i0 + 1] };
		const float h01{ sector[(j0 + 1) * n + i0] }, h11{ sector[(j0 + 1) * n + i0 + 1] };
		if (h00 >= FLT_MAX * 0.5f || h10 >= FLT_MAX * 0.5f || h01 >= FLT_MAX * 0.5f || h11 >= FLT_MAX * 0.5f)
		{
			return false; // 穴
		}
		const float h{ (h00 * (1.0f - tx) + h10 * tx) * (1.0f - tz) + (h01 * (1.0f - tx) + h11 * tx) * tz };
		outY = _translation.GetY() + _originY + h;
		return true;
	}

	bool TerrainHeightSampler::Sample(const float x, const float z, float& outY, Vector3f& outNormal) const
	{
		if (!Height(x, z, outY))
		{
			return false;
		}
		// 法線は中央差分(1 サンプル間隔)。端はサンプル失敗側を中心値で代用する。
		const float d{ _spacing };
		float hx0{ outY }, hx1{ outY }, hz0{ outY }, hz1{ outY };
		(void)Height(x - d, z, hx0);
		(void)Height(x + d, z, hx1);
		(void)Height(x, z - d, hz0);
		(void)Height(x, z + d, hz1);
		const float nx{ (hx0 - hx1) / (2.0f * d) };
		const float nz{ (hz0 - hz1) / (2.0f * d) };
		const float length{ std::sqrt(nx * nx + 1.0f + nz * nz) };
		outNormal = Vector3f{ nx / length, 1.0f / length, nz / length };
		return true;
	}
}
