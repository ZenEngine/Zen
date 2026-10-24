#include <ZnPlacementCook/PlacementGeometry.h>
#include <cstdint>

// 決定経路: 整数/固定小数のみ(float/double 禁止 = PlacementLintTest)。

namespace zen
{
	namespace
	{
		[[nodiscard]] uint32_t LoadRaw(const PlacementWorldDataLayerView& layer, uint32_t tx, uint32_t tz) noexcept
		{
			const size_t index{ static_cast<size_t>(tz) * layer.width + tx };
			if (layer.bytesPerTexel == 2)
			{
				return static_cast<const uint16_t*>(layer.data)[index];
			}
			return static_cast<const uint8_t*>(layer.data)[index];
		}

		[[nodiscard]] int32_t ClampI(int32_t v, int32_t lo, int32_t hi) noexcept { return v < lo ? lo : (v > hi ? hi : v); }

		/** 層の 1 テクセルあたりの m(Q16.16)。 */
		[[nodiscard]] Fixed TexelMeters(const PlacementWorldDataLayerView& layer) noexcept
		{
			return layer.texelsPerSector == 0 ? kFixedOne : FixedDiv(kPlacementSectorFixed, FixedFromInt(static_cast<int32_t>(layer.texelsPerSector)));
		}
	}

	bool PlacementLoadTexel(const PlacementWorldDataView& view, const PlacementWorldDataLayer layerId,
		const int32_t tx, const int32_t tz, uint32_t& outValue) noexcept
	{
		const PlacementWorldDataLayerView& layer{ view.layers[static_cast<uint32_t>(layerId)] };
		if (layer.data == nullptr || layer.width == 0 || layer.height == 0)
		{
			return false;
		}
		const int32_t cx{ ClampI(tx, 0, static_cast<int32_t>(layer.width) - 1) };
		const int32_t cz{ ClampI(tz, 0, static_cast<int32_t>(layer.height) - 1) };
		outValue = LoadRaw(layer, static_cast<uint32_t>(cx), static_cast<uint32_t>(cz));
		return true;
	}

	bool PlacementSampleWorldData(const PlacementWorldDataView& view, const PlacementWorldDataLayer layerId,
		const Fixed x, const Fixed z, Fixed& outValue) noexcept
	{
		const PlacementWorldDataLayerView& layer{ view.layers[static_cast<uint32_t>(layerId)] };
		if (layer.data == nullptr || layer.width == 0 || layer.height == 0 || layer.texelsPerSector == 0)
		{
			return false;
		}
		// テクセル座標(Q16.16)= m / (m/テクセル)。テクセル中心 = 整数座標(境界共有格子)。
		const Fixed texelM{ TexelMeters(layer) };
		const Fixed fx{ FixedDiv(x, texelM) }, fz{ FixedDiv(z, texelM) };
		const int32_t ix{ FixedFloor(fx) }, iz{ FixedFloor(fz) };
		const Fixed tx{ FixedFrac(fx) }, tz{ FixedFrac(fz) };
		uint32_t v00{}, v10{}, v01{}, v11{};
		(void)PlacementLoadTexel(view, layerId, ix, iz, v00);
		(void)PlacementLoadTexel(view, layerId, ix + 1, iz, v10);
		(void)PlacementLoadTexel(view, layerId, ix, iz + 1, v01);
		(void)PlacementLoadTexel(view, layerId, ix + 1, iz + 1, v11);
		const Fixed maxValue{ layer.bytesPerTexel == 2 ? 65535 : 255 };
		// 正規化: raw/max を Q16.16 へ(raw << 16 / max)
		const auto norm{ [maxValue](uint32_t raw) -> Fixed {
			return static_cast<Fixed>((static_cast<int64_t>(raw) << kFixedShift) / maxValue);
		} };
		const Fixed top{ FixedLerp(norm(v00), norm(v10), tx) };
		const Fixed bottom{ FixedLerp(norm(v01), norm(v11), tx) };
		Fixed value{ FixedLerp(top, bottom, tz) };
		if (layerId == PlacementWorldDataLayer::Height)
		{
			value = view.heightOffset + FixedMul(value, view.heightScale);
		}
		outValue = value;
		return true;
	}

	bool PlacementSampleHeight(const PlacementWorldDataView& view, const Fixed x, const Fixed z, Fixed& outY) noexcept
	{
		return PlacementSampleWorldData(view, PlacementWorldDataLayer::Height, x, z, outY);
	}

	FixedVec3 PlacementSampleNormal(const PlacementWorldDataView& view, const Fixed x, const Fixed z) noexcept
	{
		const PlacementWorldDataLayerView& layer{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::Height)] };
		FixedVec3 n{};
		if (layer.data == nullptr || layer.texelsPerSector == 0)
		{
			return n;
		}
		const Fixed d{ TexelMeters(layer) };
		Fixed hl{}, hr{}, hd{}, hu{};
		if (!PlacementSampleHeight(view, x - d, z, hl) || !PlacementSampleHeight(view, x + d, z, hr)
			|| !PlacementSampleHeight(view, x, z - d, hd) || !PlacementSampleHeight(view, x, z + d, hu))
		{
			return n;
		}
		// n = normalize(−(hr − hl), 2d, −(hu − hd))
		const Fixed nx{ hl - hr }, ny{ 2 * d }, nz{ hd - hu };
		const int64_t lenSq{ static_cast<int64_t>(nx) * nx + static_cast<int64_t>(ny) * ny + static_cast<int64_t>(nz) * nz };
		const Fixed len{ static_cast<Fixed>(ISqrt64(static_cast<uint64_t>(lenSq))) }; // Q16.16(√(Q32.32) = Q16.16)
		if (len == 0)
		{
			return n;
		}
		n.x = FixedDiv(nx, len);
		n.y = FixedDiv(ny, len);
		n.z = FixedDiv(nz, len);
		return n;
	}

	Fixed PlacementNormalSlopeTan(const FixedVec3& n) noexcept
	{
		if (n.y <= 0)
		{
			return kFixedMax;
		}
		const int64_t hSq{ static_cast<int64_t>(n.x) * n.x + static_cast<int64_t>(n.z) * n.z };
		const Fixed h{ static_cast<Fixed>(ISqrt64(static_cast<uint64_t>(hSq))) };
		return FixedDiv(h, n.y);
	}

	PlacementCollider MakePlacementCollider(const PlacementSpeciesDesc& species, const Fixed x, const Fixed y, const Fixed z, const Fixed scale) noexcept
	{
		PlacementCollider c{};
		c.x = x;
		c.z = z;
		c.radius = FixedMul(species.colliderRadius, scale);
		const Fixed halfHeight{ FixedMul(species.collider == PlacementColliderShape::Sphere ? species.colliderRadius : species.colliderHalfHeight, scale) };
		// 形の中心は接地点から halfHeight 上(根元が地面)。
		c.yMin = y;
		c.yMax = y + 2 * halfHeight;
		return c;
	}

	bool PlacementCollidersOverlap(const PlacementCollider& a, const PlacementCollider& b) noexcept
	{
		if (a.yMax < b.yMin || b.yMax < a.yMin)
		{
			return false;
		}
		return FixedWithin(FixedDistSq(a.x - b.x, a.z - b.z), a.radius + b.radius);
	}

	bool PlacementColliderProtrudes(const PlacementCollider& c, const int32_t sectorX, const int32_t sectorZ, const Fixed margin) noexcept
	{
		const Fixed x0{ FixedFromInt(sectorX * kPlacementSectorMeters) - margin }, x1{ FixedFromInt((sectorX + 1) * kPlacementSectorMeters) + margin };
		const Fixed z0{ FixedFromInt(sectorZ * kPlacementSectorMeters) - margin }, z1{ FixedFromInt((sectorZ + 1) * kPlacementSectorMeters) + margin };
		return c.x - c.radius < x0 || c.x + c.radius > x1 || c.z - c.radius < z0 || c.z + c.radius > z1;
	}

	bool PlacementColliderTouchesSector(const PlacementCollider& c, const int32_t sectorX, const int32_t sectorZ) noexcept
	{
		const Fixed x0{ FixedFromInt(sectorX * kPlacementSectorMeters) }, x1{ FixedFromInt((sectorX + 1) * kPlacementSectorMeters) };
		const Fixed z0{ FixedFromInt(sectorZ * kPlacementSectorMeters) }, z1{ FixedFromInt((sectorZ + 1) * kPlacementSectorMeters) };
		return c.x + c.radius >= x0 && c.x - c.radius < x1 && c.z + c.radius >= z0 && c.z - c.radius < z1;
	}

	FixedQuat FixedQuatMul(const FixedQuat& a, const FixedQuat& b) noexcept
	{
		FixedQuat r{};
		r.w = FixedMul(a.w, b.w) - FixedMul(a.x, b.x) - FixedMul(a.y, b.y) - FixedMul(a.z, b.z);
		r.x = FixedMul(a.w, b.x) + FixedMul(a.x, b.w) + FixedMul(a.y, b.z) - FixedMul(a.z, b.y);
		r.y = FixedMul(a.w, b.y) - FixedMul(a.x, b.z) + FixedMul(a.y, b.w) + FixedMul(a.z, b.x);
		r.z = FixedMul(a.w, b.z) + FixedMul(a.x, b.y) - FixedMul(a.y, b.x) + FixedMul(a.z, b.w);
		return r;
	}

	FixedQuat FixedQuatNormalize(const FixedQuat& q) noexcept
	{
		const int64_t lenSq{ static_cast<int64_t>(q.x) * q.x + static_cast<int64_t>(q.y) * q.y + static_cast<int64_t>(q.z) * q.z + static_cast<int64_t>(q.w) * q.w };
		const Fixed len{ static_cast<Fixed>(ISqrt64(static_cast<uint64_t>(lenSq))) };
		if (len == 0)
		{
			return FixedQuat{};
		}
		FixedQuat r{};
		r.x = FixedDiv(q.x, len);
		r.y = FixedDiv(q.y, len);
		r.z = FixedDiv(q.z, len);
		r.w = FixedDiv(q.w, len);
		return r;
	}

	FixedQuat FixedQuatFromYaw(const Fixed yawRadians) noexcept
	{
		FixedQuat q{};
		q.y = FixedSin(yawRadians / 2);
		q.w = FixedCos(yawRadians / 2);
		return FixedQuatNormalize(q);
	}

	FixedQuat FixedQuatFromUpToNormal(const FixedVec3& n) noexcept
	{
		// q = (cross(up, n), 1 + dot(up, n)) を正規化。up = (0,1,0): cross = (n.z, 0, −n.x)、dot = n.y。
		FixedQuat q{};
		q.x = n.z;
		q.y = 0;
		q.z = -n.x;
		q.w = kFixedOne + n.y;
		if (q.w <= 0 && q.x == 0 && q.z == 0)
		{
			// 真下: X 軸回り 180°
			q.x = kFixedOne;
			q.w = 0;
		}
		return FixedQuatNormalize(q);
	}

	FixedQuat FixedQuatNlerpFromIdentity(const FixedQuat& q, const Fixed t) noexcept
	{
		FixedQuat r{};
		r.x = FixedMul(q.x, t);
		r.y = FixedMul(q.y, t);
		r.z = FixedMul(q.z, t);
		r.w = kFixedOne + FixedMul(q.w - kFixedOne, t);
		return FixedQuatNormalize(r);
	}

	uint32_t PackSmallestThree(const FixedQuat& qIn) noexcept
	{
		const Fixed comps[4]{ qIn.x, qIn.y, qIn.z, qIn.w };
		uint32_t largest{ 0 };
		for (uint32_t i = 1; i < 4; ++i)
		{
			if (FixedAbs(comps[i]) > FixedAbs(comps[largest]))
			{
				largest = i;
			}
		}
		const bool flip{ comps[largest] < 0 };
		constexpr Fixed kInvSqrt2{ 46341 }; // 0.70710678 × 65536
		uint32_t packed{ largest << 30 };
		uint32_t shift{ 0 };
		for (uint32_t i = 0; i < 4; ++i)
		{
			if (i == largest)
			{
				continue;
			}
			Fixed c{ flip ? -comps[i] : comps[i] };
			c = FixedClamp(c, -kInvSqrt2, kInvSqrt2);
			// −1/√2..1/√2 → −511..511(丸め = +0.5 切り捨て、負は対称)
			const int64_t scaled{ static_cast<int64_t>(c) * 511 };
			const int64_t half{ static_cast<int64_t>(kInvSqrt2) / 2 };
			const int32_t v{ static_cast<int32_t>(scaled >= 0 ? (scaled + half) / kInvSqrt2 : -((-scaled + half) / kInvSqrt2)) };
			packed |= (static_cast<uint32_t>(v) & 0x3FFu) << shift;
			shift += 10;
		}
		return packed;
	}

	FixedQuat UnpackSmallestThree(const uint32_t packed) noexcept
	{
		constexpr Fixed kInvSqrt2{ 46341 };
		const uint32_t largest{ packed >> 30 };
		Fixed comps[4]{ 0, 0, 0, 0 };
		uint32_t shift{ 0 };
		int64_t sumSq{ 0 };
		for (uint32_t i = 0; i < 4; ++i)
		{
			if (i == largest)
			{
				continue;
			}
			int32_t v{ static_cast<int32_t>((packed >> shift) & 0x3FFu) };
			if (v & 0x200)
			{
				v -= 0x400; // 符号拡張
			}
			comps[i] = static_cast<Fixed>((static_cast<int64_t>(v) * kInvSqrt2) / 511);
			sumSq += static_cast<int64_t>(comps[i]) * comps[i];
			shift += 10;
		}
		const int64_t rem{ (static_cast<int64_t>(kFixedOne) * kFixedOne) - sumSq };
		comps[largest] = rem > 0 ? static_cast<Fixed>(ISqrt64(static_cast<uint64_t>(rem))) : 0;
		FixedQuat q{};
		q.x = comps[0];
		q.y = comps[1];
		q.z = comps[2];
		q.w = comps[3];
		return q;
	}

	uint32_t PlacementComputeRotation(const PlacementRulesDesc& rules, const FixedVec3& normal, const Fixed yawRadians) noexcept
	{
		const FixedQuat yaw{ FixedQuatFromYaw(yawRadians) };
		if (rules.alignToNormal <= 0)
		{
			return PackSmallestThree(yaw);
		}
		const FixedQuat align{ FixedQuatNlerpFromIdentity(FixedQuatFromUpToNormal(normal), FixedSaturate(rules.alignToNormal)) };
		return PackSmallestThree(FixedQuatNormalize(FixedQuatMul(align, yaw)));
	}
}
