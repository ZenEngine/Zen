#pragma once
// テスト用の合成 WorldData(テストなので float 可)。
#include <ZnPlacementCook/PlacementTypes.h>
#include <ZnPlacementCook/PlacementViability.h>
#include <cmath>
#include <cstdint>
#include <functional>
#include <vector>

namespace zen::test
{
	struct TestWorld final
	{
		std::vector<uint16_t> height{};
		std::vector<uint8_t> slope{};
		std::vector<uint8_t> biomeId{};
		std::vector<uint8_t> paint0{};
		PlacementWorldDataView view{};
		uint32_t sectorsX{ 0 }, sectorsZ{ 0 };
		uint32_t texelsPerSector{ 64 }; // 2 m(テストを軽く)
		float heightScale{ 100.0f };

		/** heightFn(x m, z m) → m(0..heightScale)。 */
		void Build(uint32_t sx, uint32_t sz, const std::function<float(float, float)>& heightFn, uint32_t texels = 64)
		{
			sectorsX = sx;
			sectorsZ = sz;
			texelsPerSector = texels;
			const uint32_t w{ sx * texels + 1 }, h{ sz * texels + 1 };
			const float spacing{ 128.0f / static_cast<float>(texels) };
			height.assign(static_cast<size_t>(w) * h, 0);
			slope.assign(height.size(), 0);
			for (uint32_t z = 0; z < h; ++z)
				for (uint32_t x = 0; x < w; ++x)
				{
					const float v{ heightFn(static_cast<float>(x) * spacing, static_cast<float>(z) * spacing) };
					const float t{ v / heightScale };
					height[static_cast<size_t>(z) * w + x] = static_cast<uint16_t>(std::fmin(std::fmax(t, 0.0f), 1.0f) * 65535.0f + 0.5f);
				}
			for (uint32_t z = 0; z < h; ++z)
				for (uint32_t x = 0; x < w; ++x)
				{
					const auto H{ [&](int32_t xx, int32_t zz) {
						xx = xx < 0 ? 0 : (xx >= static_cast<int32_t>(w) ? static_cast<int32_t>(w) - 1 : xx);
						zz = zz < 0 ? 0 : (zz >= static_cast<int32_t>(h) ? static_cast<int32_t>(h) - 1 : zz);
						return static_cast<float>(height[static_cast<size_t>(zz) * w + static_cast<size_t>(xx)]) / 65535.0f * heightScale;
					} };
					const float dx{ (H(static_cast<int32_t>(x) + 1, static_cast<int32_t>(z)) - H(static_cast<int32_t>(x) - 1, static_cast<int32_t>(z))) / (2.0f * spacing) };
					const float dz{ (H(static_cast<int32_t>(x), static_cast<int32_t>(z) + 1) - H(static_cast<int32_t>(x), static_cast<int32_t>(z) - 1)) / (2.0f * spacing) };
					const float deg{ std::atan(std::sqrt(dx * dx + dz * dz)) * 57.29578f };
					slope[static_cast<size_t>(z) * w + x] = static_cast<uint8_t>(std::fmin(deg / 90.0f, 1.0f) * 255.0f + 0.5f);
				}
			view = {};
			view.sectorsX = sx;
			view.sectorsZ = sz;
			view.heightOffset = 0;
			view.heightScale = static_cast<Fixed>(heightScale * 65536.0f);
			auto& hl{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::Height)] };
			hl.data = height.data();
			hl.width = w;
			hl.height = h;
			hl.texelsPerSector = texels;
			hl.bytesPerTexel = 2;
			auto& sl{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::Slope)] };
			sl.data = slope.data();
			sl.width = w;
			sl.height = h;
			sl.texelsPerSector = texels;
			sl.bytesPerTexel = 1;
		}

		void SetPaint0(const std::function<uint8_t(float, float)>& fn)
		{
			const uint32_t w{ sectorsX * texelsPerSector + 1 }, h{ sectorsZ * texelsPerSector + 1 };
			const float spacing{ 128.0f / static_cast<float>(texelsPerSector) };
			paint0.assign(static_cast<size_t>(w) * h, 0);
			for (uint32_t z = 0; z < h; ++z)
				for (uint32_t x = 0; x < w; ++x)
					paint0[static_cast<size_t>(z) * w + x] = fn(static_cast<float>(x) * spacing, static_cast<float>(z) * spacing);
			auto& l{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::Paint0)] };
			l.data = paint0.data();
			l.width = w;
			l.height = h;
			l.texelsPerSector = texelsPerSector;
			l.bytesPerTexel = 1;
		}

		void SetBiome(const std::function<uint8_t(float, float)>& fn)
		{
			const uint32_t w{ sectorsX * texelsPerSector + 1 }, h{ sectorsZ * texelsPerSector + 1 };
			const float spacing{ 128.0f / static_cast<float>(texelsPerSector) };
			biomeId.assign(static_cast<size_t>(w) * h, 0);
			for (uint32_t z = 0; z < h; ++z)
				for (uint32_t x = 0; x < w; ++x)
					biomeId[static_cast<size_t>(z) * w + x] = fn(static_cast<float>(x) * spacing, static_cast<float>(z) * spacing);
			auto& l{ view.layers[static_cast<uint32_t>(PlacementWorldDataLayer::BiomeId)] };
			l.data = biomeId.data();
			l.width = w;
			l.height = h;
			l.texelsPerSector = texelsPerSector;
			l.bytesPerTexel = 1;
		}

		/** 高さを (x, z) 近傍で書き換える(差分テスト用)。 */
		void Bump(float cx, float cz, float radius, float amount)
		{
			const uint32_t w{ sectorsX * texelsPerSector + 1 }, h{ sectorsZ * texelsPerSector + 1 };
			const float spacing{ 128.0f / static_cast<float>(texelsPerSector) };
			for (uint32_t z = 0; z < h; ++z)
				for (uint32_t x = 0; x < w; ++x)
				{
					const float dx{ static_cast<float>(x) * spacing - cx }, dz{ static_cast<float>(z) * spacing - cz };
					const float d{ std::sqrt(dx * dx + dz * dz) };
					if (d >= radius) continue;
					const float t{ 1.0f - d / radius };
					float v{ static_cast<float>(height[static_cast<size_t>(z) * w + x]) / 65535.0f * heightScale + amount * t * t };
					v = std::fmin(std::fmax(v / heightScale, 0.0f), 1.0f);
					height[static_cast<size_t>(z) * w + x] = static_cast<uint16_t>(v * 65535.0f + 0.5f);
				}
		}
	};

	[[nodiscard]] inline Fixed F(const float v) noexcept { return static_cast<Fixed>(std::lround(v * 65536.0f)); }
	[[nodiscard]] inline float FF(const Fixed v) noexcept { return static_cast<float>(v) / 65536.0f; }

	[[nodiscard]] inline PlacementLayerDesc MakeTreeLayer(const uint64_t guidLow, const float density = 4.0f)
	{
		PlacementLayerDesc l{};
		l.layerGuid = Guid{ guidLow, 0xABCDull };
		l.footprintLog2 = 3; // 16 m セル
		l.density = F(density);
		PlacementSpeciesDesc s{};
		s.meshGuid = Guid{ 0x1111ull, 0x2222ull };
		s.colliderRadius = F(2.0f);
		s.colliderHalfHeight = F(6.0f);
		s.collider = PlacementColliderShape::Capsule;
		l.species.push_back(s);
		PlacementPresetParams p{};
		p.slopeMaxDeg = F(35.0f);
		p.slopeFalloffDeg = F(5.0f);
		l.viability = BuildPresetPlacementViability(p);
		l.rules.attempts = 3;
		l.rules.maxProtrusion = F(2.0f);
		l.rules.scaleMin = F(0.8f);
		l.rules.scaleMax = F(1.2f);
		l.rules.alignToNormal = F(0.5f);
		return l;
	}
}
