#include <ZnPlacementCook/PlacementProduct.h>
#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementCook.products.generated.h>
#include <algorithm>
#include <cstring>
#include <unordered_map>

// product の I/O 境界(決定経路の外)。位置の量子化は固定小数で行い、float は封筒の表示値(minY/rangeY/AABB)だけ。

namespace zen
{
	namespace
	{
		[[nodiscard]] float FixedToFloat(const Fixed v) noexcept
		{
			return static_cast<float>(v) / static_cast<float>(kFixedOne);
		}

		/** セクタ相対 [0, 128) m → u16(丸め = +0.5 切り捨て、範囲外は clamp)。 */
		[[nodiscard]] uint16_t QuantizeSectorAxis(const Fixed v, const Fixed base) noexcept
		{
			const int64_t rel{ static_cast<int64_t>(v) - base }; // Q16.16
			if (rel <= 0)
			{
				return 0;
			}
			const int64_t q{ (rel * 65535 + static_cast<int64_t>(kPlacementSectorFixed) / 2) / kPlacementSectorFixed };
			return q >= 65535 ? 65535 : static_cast<uint16_t>(q);
		}

		[[nodiscard]] uint16_t QuantizeY(const Fixed y, const Fixed minY, const Fixed rangeY) noexcept
		{
			if (rangeY <= 0)
			{
				return 0;
			}
			const int64_t rel{ static_cast<int64_t>(y) - minY };
			if (rel <= 0)
			{
				return 0;
			}
			const int64_t q{ (rel * 65535 + static_cast<int64_t>(rangeY) / 2) / rangeY };
			return q >= 65535 ? 65535 : static_cast<uint16_t>(q);
		}
	}

	PlacementProductBuild WritePlacementProduct(
		const PlacementBakeResult& result, const Span<const PlacementLayerDesc> layers, const Guid& terrainGuid,
		const float originX, const float originY, const float originZ, const uint32_t seed)
	{
		PlacementProductBuild build{};
		ProductBlobBuilder<PlacementProduct> builder{};
		// 型テーブル(layer, species)→ index(出現順ではなく定義順 = 決定的)
		std::vector<PlacementTypeRecord> types{};
		std::unordered_map<uint64_t, uint32_t> typeIndex{};
		for (uint32_t l = 0; l < layers.size(); ++l)
		{
			for (uint32_t s = 0; s < layers[l].species.size(); ++s)
			{
				PlacementTypeRecord t{};
				t.meshGuid = layers[l].species[s].meshGuid;
				t.layerIndex = l;
				t.speciesIndex = s;
				t.flags = (layers[l].essential ? 1u : 0u)
					| (layers[l].rules.collision == PlacementCollision::Static ? 2u : 0u)
					| (layers[l].rules.collision == PlacementCollision::Entity ? 4u : 0u);
				typeIndex[(static_cast<uint64_t>(l) << 32) | s] = static_cast<uint32_t>(types.size());
				types.push_back(t);
			}
		}
		std::vector<PlacementSectorRecord> sectorRecords{};
		sectorRecords.reserve(result.sectors.size());
		for (const PlacedSectorResult& sector : result.sectors)
		{
			PlacementSectorRecord rec{};
			rec.sectorX = sector.sectorX;
			rec.sectorZ = sector.sectorZ;
			rec.inputHashLow = static_cast<uint32_t>(sector.inputHash & 0xFFFFFFFFu);
			rec.inputHashHigh = static_cast<uint32_t>(sector.inputHash >> 32);
			rec.instanceCount = static_cast<uint32_t>(sector.instances.size());
			if (sector.instances.empty())
			{
				sectorRecords.push_back(rec);
				continue;
			}
			Fixed minY{ kFixedMax }, maxY{ kFixedMin };
			Fixed minX{ kFixedMax }, maxX{ kFixedMin }, minZ{ kFixedMax }, maxZ{ kFixedMin };
			for (const PlacedInstanceResult& inst : sector.instances)
			{
				minY = FixedMin(minY, inst.y);
				maxY = FixedMax(maxY, inst.y);
				Fixed r{ 0 };
				Fixed h{ 0 };
				if (inst.layerIndex < layers.size() && inst.speciesIndex < layers[inst.layerIndex].species.size())
				{
					const PlacementSpeciesDesc& sp{ layers[inst.layerIndex].species[inst.speciesIndex] };
					r = FixedMul(sp.colliderRadius, inst.scale);
					h = 2 * FixedMul(sp.collider == PlacementColliderShape::Sphere ? sp.colliderRadius : sp.colliderHalfHeight, inst.scale);
				}
				minX = FixedMin(minX, inst.x - r);
				maxX = FixedMax(maxX, inst.x + r);
				minZ = FixedMin(minZ, inst.z - r);
				maxZ = FixedMax(maxZ, inst.z + r);
				maxY = FixedMax(maxY, inst.y + h);
			}
			const Fixed rangeY{ maxY - minY };
			rec.minY = FixedToFloat(minY);
			rec.rangeY = FixedToFloat(rangeY);
			rec.boundsMinX = FixedToFloat(minX);
			rec.boundsMinY = FixedToFloat(minY);
			rec.boundsMinZ = FixedToFloat(minZ);
			rec.boundsMaxX = FixedToFloat(maxX);
			rec.boundsMaxY = FixedToFloat(maxY);
			rec.boundsMaxZ = FixedToFloat(maxZ);
			const Fixed baseX{ FixedFromInt(sector.sectorX * kPlacementSectorMeters) };
			const Fixed baseZ{ FixedFromInt(sector.sectorZ * kPlacementSectorMeters) };
			std::vector<PlacedInstanceProduct> instances{};
			std::vector<PlacedInstanceIdProduct> ids{};
			std::vector<PlacedInstanceExactProduct> exact{};
			instances.reserve(sector.instances.size());
			ids.reserve(sector.instances.size());
			exact.reserve(sector.instances.size());
			std::unordered_map<uint64_t, uint32_t> indexOf{};
			for (uint32_t i = 0; i < sector.instances.size(); ++i)
			{
				indexOf[sector.instances[i].candidateId] = i;
			}
			for (const PlacedInstanceResult& inst : sector.instances)
			{
				PlacedInstanceProduct p{};
				const auto found{ typeIndex.find((static_cast<uint64_t>(inst.layerIndex) << 32) | inst.speciesIndex) };
				p.type = static_cast<uint8_t>(found != typeIndex.end() ? (found->second > 255 ? 255 : found->second) : 0);
				p.flags = inst.flags;
				p.px = QuantizeSectorAxis(inst.x, baseX);
				p.pz = QuantizeSectorAxis(inst.z, baseZ);
				p.py = QuantizeY(inst.y, minY, rangeY);
				p.scaleHalf = FixedToHalfBits(inst.scale);
				p.rotation = inst.rotation;
				p.seed = inst.seed;
				instances.push_back(p);
				PlacedInstanceIdProduct id{};
				id.candidateId = inst.candidateId;
				id.layerIndex = static_cast<uint16_t>(inst.layerIndex);
				id.viability = inst.viability;
				const auto parent{ inst.parentId != 0 ? indexOf.find(inst.parentId) : indexOf.end() };
				id.parentIndex = parent != indexOf.end() ? parent->second : kPlacementInvalidIndex;
				ids.push_back(id);
				PlacedInstanceExactProduct ex{};
				ex.parentId = inst.parentId;
				ex.x = inst.x;
				ex.y = inst.y;
				ex.z = inst.z;
				ex.scale = inst.scale;
				ex.speciesIndex = inst.speciesIndex;
				ex.depth = inst.depth;
				exact.push_back(ex);
			}
			std::vector<std::byte> instanceBytes(instances.size() * sizeof(PlacedInstanceProduct));
			std::memcpy(instanceBytes.data(), instances.data(), instanceBytes.size());
			std::vector<std::byte> idBytes(ids.size() * sizeof(PlacedInstanceIdProduct));
			std::memcpy(idBytes.data(), ids.data(), idBytes.size());
			rec.instanceChunk = static_cast<uint32_t>(build.bulks.size());
			build.bulks.push_back(std::move(instanceBytes));
			rec.idChunk = static_cast<uint32_t>(build.bulks.size());
			build.bulks.push_back(std::move(idBytes));
			std::vector<std::byte> exactBytes(exact.size() * sizeof(PlacedInstanceExactProduct));
			std::memcpy(exactBytes.data(), exact.data(), exactBytes.size());
			rec.exactChunk = static_cast<uint32_t>(build.bulks.size());
			build.bulks.push_back(std::move(exactBytes));
			sectorRecords.push_back(rec);
		}
		PlacementProduct& root{ builder.Root() };
		root.originX = originX;
		root.originY = originY;
		root.originZ = originZ;
		root.sectorSize = static_cast<float>(kPlacementSectorMeters);
		root.sectorsX = result.sectorsX;
		root.sectorsZ = result.sectorsZ;
		root.types = builder.Append(Span<const PlacementTypeRecord>{ types.data(), types.size() });
		root.sectors = builder.Append(Span<const PlacementSectorRecord>{ sectorRecords.data(), sectorRecords.size() });
		root.terrainGuid = terrainGuid;
		root.seed = seed;
		root.layerCount = static_cast<uint32_t>(layers.size());
		build.blob = builder.Finish();
		return build;
	}

	bool DecodePlacementProductResult(const PlacementProduct& root, const Span<const PlacementSectorRecord> sectors,
		const Span<const PlacementTypeRecord> types, const PlacementChunkReader readChunk, void* context, PlacementBakeResult& out)
	{
		out = PlacementBakeResult{};
		if (readChunk == nullptr || root.sectorsX == 0 || root.sectorsZ == 0 || sectors.size() != static_cast<size_t>(root.sectorsX) * root.sectorsZ)
		{
			return false;
		}
		out.sectorsX = root.sectorsX;
		out.sectorsZ = root.sectorsZ;
		out.sectors.resize(sectors.size());
		std::vector<std::byte> instBytes{}, idBytes{}, exactBytes{};
		for (size_t s = 0; s < sectors.size(); ++s)
		{
			const PlacementSectorRecord& rec{ sectors[s] };
			PlacedSectorResult& result{ out.sectors[s] };
			result.sectorX = rec.sectorX;
			result.sectorZ = rec.sectorZ;
			result.inputHash = (static_cast<uint64_t>(rec.inputHashHigh) << 32) | rec.inputHashLow;
			if (rec.instanceCount == 0)
			{
				continue;
			}
			if (rec.idChunk == kPlacementInvalidChunk || rec.exactChunk == kPlacementInvalidChunk
				|| !readChunk(context, rec.instanceChunk, instBytes) || !readChunk(context, rec.idChunk, idBytes) || !readChunk(context, rec.exactChunk, exactBytes)
				|| instBytes.size() < static_cast<size_t>(rec.instanceCount) * sizeof(PlacedInstanceProduct)
				|| idBytes.size() < static_cast<size_t>(rec.instanceCount) * sizeof(PlacedInstanceIdProduct)
				|| exactBytes.size() < static_cast<size_t>(rec.instanceCount) * sizeof(PlacedInstanceExactProduct))
			{
				return false;
			}
			result.instances.resize(rec.instanceCount);
			for (uint32_t i = 0; i < rec.instanceCount; ++i)
			{
				PlacedInstanceProduct p{};
				PlacedInstanceIdProduct id{};
				PlacedInstanceExactProduct ex{};
				std::memcpy(&p, instBytes.data() + static_cast<size_t>(i) * sizeof(p), sizeof(p));
				std::memcpy(&id, idBytes.data() + static_cast<size_t>(i) * sizeof(id), sizeof(id));
				std::memcpy(&ex, exactBytes.data() + static_cast<size_t>(i) * sizeof(ex), sizeof(ex));
				PlacedInstanceResult& r{ result.instances[i] };
				r.candidateId = id.candidateId;
				r.parentId = ex.parentId;
				r.layerIndex = id.layerIndex;
				r.speciesIndex = ex.speciesIndex;
				if (p.type < types.size())
				{
					r.layerIndex = types[p.type].layerIndex;
					r.speciesIndex = types[p.type].speciesIndex;
				}
				r.x = ex.x;
				r.y = ex.y;
				r.z = ex.z;
				r.scale = ex.scale;
				r.rotation = p.rotation;
				r.viability = id.viability;
				r.seed = p.seed;
				r.flags = p.flags;
				r.depth = ex.depth;
			}
		}
		return true;
	}

	float HalfBitsToFloat(const uint16_t bits) noexcept
	{
		const uint32_t sign{ (bits & 0x8000u) ? 1u : 0u };
		const uint32_t exponent{ (bits >> 10) & 0x1Fu };
		const uint32_t mantissa{ bits & 0x3FFu };
		float value{ 0.0f };
		if (exponent == 0)
		{
			value = static_cast<float>(mantissa) / 1024.0f / 16384.0f; // 2^-14 × m/1024
		}
		else if (exponent == 31)
		{
			value = 65504.0f;
		}
		else
		{
			float scale{ 1.0f };
			int32_t e{ static_cast<int32_t>(exponent) - 15 };
			while (e > 0) { scale *= 2.0f; --e; }
			while (e < 0) { scale *= 0.5f; ++e; }
			value = (1.0f + static_cast<float>(mantissa) / 1024.0f) * scale;
		}
		return sign ? -value : value;
	}

	PlacedInstanceDecoded DecodePlacedInstance(const PlacementSectorRecord& sector, const PlacedInstanceProduct& instance, const float sectorSize) noexcept
	{
		PlacedInstanceDecoded d{};
		d.x = static_cast<float>(sector.sectorX) * sectorSize + static_cast<float>(instance.px) / 65535.0f * sectorSize;
		d.z = static_cast<float>(sector.sectorZ) * sectorSize + static_cast<float>(instance.pz) / 65535.0f * sectorSize;
		d.y = sector.minY + static_cast<float>(instance.py) / 65535.0f * sector.rangeY;
		d.scale = HalfBitsToFloat(instance.scaleHalf);
		return d;
	}
}
