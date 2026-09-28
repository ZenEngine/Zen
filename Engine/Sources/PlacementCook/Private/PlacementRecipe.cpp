#include <ZnPlacementCook/PlacementRecipe.h>
#include <cstring>

namespace zen
{
	namespace
	{
		class Reader final
		{
		public:
			explicit Reader(const Span<const std::byte> bytes) : _bytes{ bytes } {}
			[[nodiscard]] bool Ok() const noexcept { return _ok; }
			template<class T>
			[[nodiscard]] T Get() noexcept
			{
				T v{};
				if (!_ok || _pos + sizeof(T) > _bytes.size())
				{
					_ok = false;
					return v;
				}
				std::memcpy(&v, _bytes.data() + _pos, sizeof(T));
				_pos += sizeof(T);
				return v;
			}
			void Skip(const size_t n) noexcept
			{
				if (_pos + n > _bytes.size())
				{
					_ok = false;
					return;
				}
				_pos += n;
			}
			[[nodiscard]] bool CanRead(const size_t n) const noexcept { return _ok && _pos + n <= _bytes.size(); }

		private:
			Span<const std::byte> _bytes;
			size_t _pos{ 0 };
			bool _ok{ true };
		};

		class Writer final
		{
		public:
			template<class T>
			void Put(const T& v)
			{
				const auto* p{ reinterpret_cast<const std::byte*>(&v) };
				_bytes.insert(_bytes.end(), p, p + sizeof(T));
			}
			void Pad(const size_t n) { _bytes.insert(_bytes.end(), n, std::byte{ 0 }); }
			[[nodiscard]] std::vector<std::byte> Take() { return std::move(_bytes); }

		private:
			std::vector<std::byte> _bytes{};
		};
	}

	bool ReadPlacementRecipe(const Span<const std::byte> bytes, std::vector<PlacementLayerDesc>& out)
	{
		out.clear();
		Reader r{ bytes };
		if (r.Get<uint32_t>() != kPlacementRecipeMagic)
		{
			return false;
		}
		// v1 = バイオームは専用の BiomeId 層に固定(biomeLayer の欄が無い。pad u16)。v2 = pad の先頭 u8 が biomeLayer。
		const uint32_t version{ r.Get<uint32_t>() };
		if (version != 1 && version != kPlacementRecipeVersion)
		{
			return false;
		}
		const uint32_t layerCount{ r.Get<uint32_t>() };
		if (!r.Ok() || layerCount > 4096)
		{
			return false;
		}
		out.reserve(layerCount);
		for (uint32_t i = 0; i < layerCount; ++i)
		{
			PlacementLayerDesc l{};
			l.layerGuid.low = r.Get<uint64_t>();
			l.layerGuid.high = r.Get<uint64_t>();
			l.latticeVersion = r.Get<uint32_t>();
			l.tier = static_cast<PlacementTier>(r.Get<uint8_t>());
			l.essential = r.Get<uint8_t>() != 0;
			l.footprintLog2 = r.Get<uint8_t>();
			l.biomeId = r.Get<uint8_t>();
			l.density = r.Get<int32_t>();
			l.exclusionGroup = r.Get<uint16_t>();
			if (version >= 2)
			{
				l.biomeLayer = r.Get<uint8_t>();
				r.Skip(1);
				if (l.biomeLayer >= kPlacementWorldDataLayerCount)
				{
					return false;
				}
			}
			else
			{
				r.Skip(2);
			}
			l.priorityRadius = r.Get<int32_t>();
			l.priority = r.Get<int32_t>();
			const uint32_t speciesCount{ r.Get<uint32_t>() };
			if (!r.Ok() || speciesCount > 256 || !r.CanRead(static_cast<size_t>(speciesCount) * 40))
			{
				return false;
			}
			for (uint32_t s = 0; s < speciesCount; ++s)
			{
				PlacementSpeciesDesc sp{};
				sp.meshGuid.low = r.Get<uint64_t>();
				sp.meshGuid.high = r.Get<uint64_t>();
				sp.weight = r.Get<int32_t>();
				sp.collider = static_cast<PlacementColliderShape>(r.Get<uint8_t>());
				r.Skip(3);
				sp.colliderRadius = r.Get<int32_t>();
				sp.colliderHalfHeight = r.Get<int32_t>();
				sp.sizeByViabilityMin = r.Get<int32_t>();
				sp.sizeByViabilityMax = r.Get<int32_t>();
				l.species.push_back(sp);
			}
			l.rules.alignToNormal = r.Get<int32_t>();
			l.rules.yaw = static_cast<PlacementYawMode>(r.Get<uint8_t>());
			l.rules.collision = static_cast<PlacementCollision>(r.Get<uint8_t>());
			l.rules.attempts = r.Get<uint8_t>();
			r.Skip(1);
			l.rules.scaleMin = r.Get<int32_t>();
			l.rules.scaleMax = r.Get<int32_t>();
			l.rules.sink = r.Get<int32_t>();
			l.rules.maxProtrusion = r.Get<int32_t>();
			l.rules.slopeLimitTan = r.Get<int32_t>();
			l.budget.maxPerSector = r.Get<uint32_t>();
			l.budget.qualityTier = r.Get<uint8_t>();
			r.Skip(3);
			const uint32_t childCount{ r.Get<uint32_t>() };
			if (!r.Ok() || childCount > 64 || !r.CanRead(static_cast<size_t>(childCount) * 4))
			{
				return false;
			}
			for (uint32_t c = 0; c < childCount; ++c)
			{
				l.children.push_back(r.Get<uint32_t>());
			}
			l.childCount = r.Get<uint8_t>();
			r.Skip(3);
			l.childOffsetMax = r.Get<int32_t>();
			l.rootPatchRadius = r.Get<int32_t>();
			l.rootPatchHeight = r.Get<int32_t>();
			const uint32_t instrCount{ r.Get<uint32_t>() };
			if (!r.Ok() || instrCount > 4096 || !r.CanRead(static_cast<size_t>(instrCount) * 24))
			{
				return false;
			}
			for (uint32_t n = 0; n < instrCount; ++n)
			{
				PlacementInstr in{};
				in.op = static_cast<PlacementOpCode>(r.Get<uint8_t>());
				in.dst = r.Get<uint8_t>();
				in.a = r.Get<uint8_t>();
				in.b = r.Get<uint8_t>();
				in.c = r.Get<uint8_t>();
				in.layer = r.Get<uint8_t>();
				r.Skip(2);
				in.p0 = r.Get<int32_t>();
				in.p1 = r.Get<int32_t>();
				in.p2 = r.Get<int32_t>();
				in.p3 = r.Get<int32_t>();
				l.viability.instrs.push_back(in);
			}
			const uint32_t curveCount{ r.Get<uint32_t>() };
			if (!r.Ok() || curveCount > 65536 || !r.CanRead(static_cast<size_t>(curveCount) * 4))
			{
				return false;
			}
			for (uint32_t c = 0; c < curveCount; ++c)
			{
				l.viability.curvePoints.push_back(r.Get<int32_t>());
			}
			if (!r.Ok())
			{
				return false;
			}
			out.push_back(std::move(l));
		}
		return r.Ok();
	}

	std::vector<std::byte> WritePlacementRecipe(const Span<const PlacementLayerDesc> layers)
	{
		Writer w{};
		w.Put(kPlacementRecipeMagic);
		w.Put(kPlacementRecipeVersion);
		w.Put(static_cast<uint32_t>(layers.size()));
		for (const PlacementLayerDesc& l : layers)
		{
			w.Put(l.layerGuid.low);
			w.Put(l.layerGuid.high);
			w.Put(l.latticeVersion);
			w.Put(static_cast<uint8_t>(l.tier));
			w.Put(static_cast<uint8_t>(l.essential ? 1 : 0));
			w.Put(l.footprintLog2);
			w.Put(l.biomeId);
			w.Put(l.density);
			w.Put(l.exclusionGroup);
			w.Put(l.biomeLayer);
			w.Pad(1);
			w.Put(l.priorityRadius);
			w.Put(l.priority);
			w.Put(static_cast<uint32_t>(l.species.size()));
			for (const PlacementSpeciesDesc& sp : l.species)
			{
				w.Put(sp.meshGuid.low);
				w.Put(sp.meshGuid.high);
				w.Put(sp.weight);
				w.Put(static_cast<uint8_t>(sp.collider));
				w.Pad(3);
				w.Put(sp.colliderRadius);
				w.Put(sp.colliderHalfHeight);
				w.Put(sp.sizeByViabilityMin);
				w.Put(sp.sizeByViabilityMax);
			}
			w.Put(l.rules.alignToNormal);
			w.Put(static_cast<uint8_t>(l.rules.yaw));
			w.Put(static_cast<uint8_t>(l.rules.collision));
			w.Put(l.rules.attempts);
			w.Pad(1);
			w.Put(l.rules.scaleMin);
			w.Put(l.rules.scaleMax);
			w.Put(l.rules.sink);
			w.Put(l.rules.maxProtrusion);
			w.Put(l.rules.slopeLimitTan);
			w.Put(l.budget.maxPerSector);
			w.Put(l.budget.qualityTier);
			w.Pad(3);
			w.Put(static_cast<uint32_t>(l.children.size()));
			for (const uint32_t c : l.children)
			{
				w.Put(c);
			}
			w.Put(l.childCount);
			w.Pad(3);
			w.Put(l.childOffsetMax);
			w.Put(l.rootPatchRadius);
			w.Put(l.rootPatchHeight);
			w.Put(static_cast<uint32_t>(l.viability.instrs.size()));
			for (const PlacementInstr& in : l.viability.instrs)
			{
				w.Put(static_cast<uint8_t>(in.op));
				w.Put(in.dst);
				w.Put(in.a);
				w.Put(in.b);
				w.Put(in.c);
				w.Put(in.layer);
				w.Pad(2);
				w.Put(in.p0);
				w.Put(in.p1);
				w.Put(in.p2);
				w.Put(in.p3);
			}
			w.Put(static_cast<uint32_t>(l.viability.curvePoints.size()));
			for (const Fixed p : l.viability.curvePoints)
			{
				w.Put(p);
			}
		}
		return w.Take();
	}
}
