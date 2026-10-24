#include <ZnPlacementCook/PlacementOverrides.h>
#include <cstring>

namespace zen
{
	PlacementOverrideRecord ToPlacementOverrideRecord(const PlacementOverride& o) noexcept
	{
		PlacementOverrideRecord r{};
		r.candidateId = o.candidateId;
		r.op = static_cast<uint8_t>(o.op);
		r.seed = o.seed;
		r.layerIndex = o.layerIndex;
		r.speciesIndex = o.speciesIndex;
		r.currentSectorX = o.currentSectorX;
		r.currentSectorZ = o.currentSectorZ;
		r.x = o.x;
		r.y = o.y;
		r.z = o.z;
		r.scale = o.scale;
		r.rotation = o.rotation;
		return r;
	}

	PlacementOverride FromPlacementOverrideRecord(const PlacementOverrideRecord& r) noexcept
	{
		PlacementOverride o{};
		o.candidateId = r.candidateId;
		o.op = r.op > 2 ? PlacementOverrideOp::Delete : static_cast<PlacementOverrideOp>(r.op);
		o.seed = r.seed;
		o.layerIndex = r.layerIndex;
		o.speciesIndex = r.speciesIndex;
		o.currentSectorX = r.currentSectorX;
		o.currentSectorZ = r.currentSectorZ;
		o.x = r.x;
		o.y = r.y;
		o.z = r.z;
		o.scale = r.scale;
		o.rotation = r.rotation;
		return o;
	}

	std::vector<std::byte> WritePlacementOverrides(const Span<const PlacementOverride> overrides)
	{
		std::vector<std::byte> bytes(12 + overrides.size() * sizeof(PlacementOverrideRecord));
		const uint32_t magic{ kPlacementOverridesMagic }, version{ kPlacementOverridesVersion }, count{ static_cast<uint32_t>(overrides.size()) };
		std::memcpy(bytes.data(), &magic, 4);
		std::memcpy(bytes.data() + 4, &version, 4);
		std::memcpy(bytes.data() + 8, &count, 4);
		for (size_t i = 0; i < overrides.size(); ++i)
		{
			const PlacementOverrideRecord r{ ToPlacementOverrideRecord(overrides[i]) };
			std::memcpy(bytes.data() + 12 + i * sizeof(PlacementOverrideRecord), &r, sizeof(r));
		}
		return bytes;
	}

	bool ReadPlacementOverrides(const Span<const std::byte> bytes, std::vector<PlacementOverride>& out)
	{
		out.clear();
		if (bytes.size() < 12)
		{
			return false;
		}
		uint32_t magic{}, version{}, count{};
		std::memcpy(&magic, bytes.data(), 4);
		std::memcpy(&version, bytes.data() + 4, 4);
		std::memcpy(&count, bytes.data() + 8, 4);
		if (magic != kPlacementOverridesMagic || version != kPlacementOverridesVersion
			|| bytes.size() < 12 + static_cast<size_t>(count) * sizeof(PlacementOverrideRecord))
		{
			return false;
		}
		out.reserve(count);
		for (uint32_t i = 0; i < count; ++i)
		{
			PlacementOverrideRecord r{};
			std::memcpy(&r, bytes.data() + 12 + static_cast<size_t>(i) * sizeof(PlacementOverrideRecord), sizeof(r));
			out.push_back(FromPlacementOverrideRecord(r));
		}
		return true;
	}
}
