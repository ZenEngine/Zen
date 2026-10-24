#include <ZnEngine/Terrain/TerrainWorldData.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <algorithm>
#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		constexpr uint32_t kN{ kTerrainSamplesPerNode };
		constexpr uint32_t kQ{ kTerrainQuadsPerNode };
	}

	TerrainWorldData::TerrainWorldData(const ResTerrain& terrain, const Vector3f& terrainTranslation)
		: _terrain{ terrain }
		, _translation{ terrainTranslation }
	{
		const TerrainProduct* product{ terrain.Product() };
		if (product == nullptr || product->sectorsX == 0 || product->sectorsZ == 0 || product->lodCount == 0)
		{
			return;
		}
		_sectorsX = product->sectorsX;
		_sectorsZ = product->sectorsZ;
		_lodCount = product->lodCount;
		_nodeCount = static_cast<uint32_t>(terrain.Nodes().size());
		_spacing = product->sampleSpacing;
		_sectorSize = _spacing * static_cast<float>(kQ);
		_originX = product->originX + terrainTranslation.GetX();
		_originZ = product->originZ + terrainTranslation.GetZ();
		_heightOffset = product->originY + product->heightOffset + terrainTranslation.GetY();
		_heightScale = product->heightScale;
		_valid = _nodeCount > 0;
	}

	bool TerrainWorldData::HasSlot(const TerrainWorldDataSlot slot) const noexcept
	{
		TerrainWorldDataLayer layer{};
		switch (slot)
		{
		case TerrainWorldDataSlot::Height: return _valid;
		case TerrainWorldDataSlot::MaterialId: return _valid && !_terrain.Nodes().empty() && _terrain.Nodes()[0].materialChunk != kTerrainInvalidChunk;
		default: return _valid && TerrainWorldDataLayerForSlot(slot, layer) && _terrain.HasWorldDataLayer(layer);
		}
	}

	uint32_t TerrainWorldData::NodeIndex(const uint32_t lod, const uint32_t gx, const uint32_t gz) const noexcept
	{
		const auto gridW{ [&](uint32_t l) { return (_sectorsX + (1u << l) - 1u) >> l; } };
		const auto gridH{ [&](uint32_t l) { return (_sectorsZ + (1u << l) - 1u) >> l; } };
		uint32_t base{ 0 };
		for (uint32_t l = _lodCount; l > lod + 1u; --l)
		{
			base += gridW(l - 1u) * gridH(l - 1u);
		}
		return base + gz * gridW(lod) + gx;
	}

	bool TerrainWorldData::Locate(const float x, const float z, const uint32_t lod,
		uint32_t& outNodeIndex, float& outTexelX, float& outTexelZ) const noexcept
	{
		outNodeIndex = kTerrainInvalidNode;
		outTexelX = outTexelZ = 0.0f;
		if (!_valid || lod >= _lodCount || _sectorSize <= 0.0f)
		{
			return false;
		}
		const float nodeSize{ _sectorSize * static_cast<float>(1u << lod) };
		const float lx{ x - _originX };
		const float lz{ z - _originZ };
		const float ex{ static_cast<float>(_sectorsX) * _sectorSize };
		const float ez{ static_cast<float>(_sectorsZ) * _sectorSize };
		if (lx < 0.0f || lz < 0.0f || lx > ex || lz > ez)
		{
			return false;
		}
		const uint32_t gridW{ (_sectorsX + (1u << lod) - 1u) >> lod };
		const uint32_t gridH{ (_sectorsZ + (1u << lod) - 1u) >> lod };
		const uint32_t gx{ (std::min)(static_cast<uint32_t>(lx / nodeSize), gridW - 1u) };
		const uint32_t gz{ (std::min)(static_cast<uint32_t>(lz / nodeSize), gridH - 1u) };
		const float texelSize{ _spacing * static_cast<float>(1u << lod) };
		outTexelX = std::clamp((lx - static_cast<float>(gx) * nodeSize) / texelSize, 0.0f, static_cast<float>(kQ));
		outTexelZ = std::clamp((lz - static_cast<float>(gz) * nodeSize) / texelSize, 0.0f, static_cast<float>(kQ));
		outNodeIndex = NodeIndex(lod, gx, gz);
		return outNodeIndex < _nodeCount;
	}

	const std::vector<uint8_t>* TerrainWorldData::NodeBytes(const TerrainWorldDataSlot slot, const uint32_t nodeIndex) const
	{
		const uint64_t key{ (static_cast<uint64_t>(slot) << 32) | nodeIndex };
		const auto found{ _cache.find(key) };
		if (found != _cache.end())
		{
			return found->second.empty() ? nullptr : &found->second;
		}
		std::vector<uint8_t>& bytes{ _cache[key] };
		switch (slot)
		{
		case TerrainWorldDataSlot::Height:
		{
			std::vector<uint16_t> h{};
			if (_terrain.ReadNodeHeights(nodeIndex, h))
			{
				bytes.resize(h.size() * sizeof(uint16_t));
				std::memcpy(bytes.data(), h.data(), bytes.size());
			}
			break;
		}
		case TerrainWorldDataSlot::MaterialId: (void)_terrain.ReadNodeMaterialIds(nodeIndex, bytes); break;
		default:
		{
			TerrainWorldDataLayer layer{};
			if (TerrainWorldDataLayerForSlot(slot, layer))
			{
				(void)_terrain.ReadNodeWorldData(nodeIndex, layer, bytes);
			}
			break;
		}
		}
		return bytes.empty() ? nullptr : &bytes;
	}

	bool TerrainWorldData::LoadTexel(const TerrainWorldDataSlot slot, const uint32_t nodeIndex,
		const uint32_t i, const uint32_t j, uint32_t& outValue) const
	{
		outValue = 0;
		if (i >= kN || j >= kN)
		{
			return false;
		}
		const std::vector<uint8_t>* bytes{ NodeBytes(slot, nodeIndex) };
		if (bytes == nullptr)
		{
			return false;
		}
		const size_t index{ static_cast<size_t>(j) * kN + i };
		if (slot == TerrainWorldDataSlot::Height)
		{
			uint16_t v{};
			std::memcpy(&v, bytes->data() + index * 2, 2);
			outValue = v;
		}
		else
		{
			outValue = (*bytes)[index];
		}
		return true;
	}

	bool TerrainWorldData::SampleUnorm(const TerrainWorldDataSlot slot, const float x, const float z, const uint32_t lod, float& outValue) const
	{
		outValue = 0.0f;
		uint32_t node{};
		float tx{}, tz{};
		if (!Locate(x, z, lod, node, tx, tz))
		{
			return false;
		}
		const uint32_t i0{ (std::min)(static_cast<uint32_t>(tx), kQ - 1u) };
		const uint32_t j0{ (std::min)(static_cast<uint32_t>(tz), kQ - 1u) };
		const float fx{ std::clamp(tx - static_cast<float>(i0), 0.0f, 1.0f) };
		const float fz{ std::clamp(tz - static_cast<float>(j0), 0.0f, 1.0f) };
		uint32_t v00{}, v10{}, v01{}, v11{};
		if (!LoadTexel(slot, node, i0, j0, v00) || !LoadTexel(slot, node, i0 + 1, j0, v10)
			|| !LoadTexel(slot, node, i0, j0 + 1, v01) || !LoadTexel(slot, node, i0 + 1, j0 + 1, v11))
		{
			return false;
		}
		const float maxValue{ slot == TerrainWorldDataSlot::Height ? 65535.0f : 255.0f };
		const float a{ static_cast<float>(v00) / maxValue }, b{ static_cast<float>(v10) / maxValue };
		const float c{ static_cast<float>(v01) / maxValue }, d{ static_cast<float>(v11) / maxValue };
		outValue = (a + (b - a) * fx) + ((c + (d - c) * fx) - (a + (b - a) * fx)) * fz;
		return true;
	}

	bool TerrainWorldData::SampleHeight(const float x, const float z, const uint32_t lod, float& outY) const
	{
		float v{};
		outY = 0.0f;
		if (!SampleUnorm(TerrainWorldDataSlot::Height, x, z, lod, v))
		{
			return false;
		}
		outY = _heightOffset + v * _heightScale;
		return true;
	}

	bool TerrainWorldData::SampleSlopeDegrees(const float x, const float z, const uint32_t lod, float& outDegrees) const
	{
		float v{};
		outDegrees = 0.0f;
		if (!SampleUnorm(TerrainWorldDataSlot::Slope, x, z, lod, v))
		{
			return false;
		}
		outDegrees = v * kTerrainSlopeMaxDegrees;
		return true;
	}

	bool TerrainWorldData::SampleCurvature(const float x, const float z, const uint32_t lod, float& outCurvature) const
	{
		float v{};
		outCurvature = 0.0f;
		if (!SampleUnorm(TerrainWorldDataSlot::Curvature, x, z, lod, v))
		{
			return false;
		}
		outCurvature = (v * 255.0f - static_cast<float>(kTerrainCurvatureZero)) / 127.0f * kTerrainCurvatureRange;
		return true;
	}
}
