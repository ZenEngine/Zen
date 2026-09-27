// 決定性: このモジュールの純関数は GPU(precise)とバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/BrushApply.h>
#include <ZnTerrainCook/TerrainProduct.h> // kTerrainSamplesPerNode
#include <algorithm>
#include <cmath>

namespace zen
{
	float TerrainBrushWeightSq(const float distanceSq, const float radius, const float hardness) noexcept
	{
		return TerrainBrushWeightSq(distanceSq, radius, hardness, TerrainBrushFalloff::Smooth);
	}

	float TerrainBrushWeightSq(const float distanceSq, const float radius, const float hardness, const TerrainBrushFalloff falloff) noexcept
	{
		if (radius <= 0.0f) return 0.0f;
		const float radiusSq{ radius * radius };
		if (distanceSq >= radiusSq) return 0.0f;
		const float innerR{ radius * std::clamp(hardness, 0.0f, 0.999f) };
		const float innerSq{ innerR * innerR };
		if (distanceSq <= innerSq) return 1.0f;
		const float t{ (distanceSq - innerSq) / (radiusSq - innerSq) }; // 距離² の正規化(0 = 内周、1 = 外周)
		switch (falloff)
		{
		case TerrainBrushFalloff::Linear:
		{
			const float s{ std::sqrt(t) };
			return 1.0f - s;
		}
		case TerrainBrushFalloff::Spherical:
			return std::sqrt(1.0f - t);
		case TerrainBrushFalloff::Tip:
		{
			const float s{ std::sqrt(t) };
			const float q{ 1.0f - s };
			return 1.0f - std::sqrt(1.0f - q * q);
		}
		default:
		{
			const float s{ t * t * (3.0f - 2.0f * t) }; // smoothstep(0,1,t)
			return 1.0f - s;
		}
		}
	}

	float TerrainBrushMaskSample(const TerrainBrushMask& mask, const float u, const float v) noexcept
	{
		if (!mask.IsValid()) return 1.0f;
		const float fx{ std::clamp(u, 0.0f, 1.0f) * static_cast<float>(mask.width - 1) };
		const float fy{ std::clamp(v, 0.0f, 1.0f) * static_cast<float>(mask.height - 1) };
		const int32_t x0{ static_cast<int32_t>(fx) }, y0{ static_cast<int32_t>(fy) };
		const int32_t x1{ (std::min)(x0 + 1, static_cast<int32_t>(mask.width) - 1) }, y1{ (std::min)(y0 + 1, static_cast<int32_t>(mask.height) - 1) };
		const float tx{ fx - static_cast<float>(x0) }, ty{ fy - static_cast<float>(y0) };
		const auto at{ [&](int32_t x, int32_t y) { return static_cast<float>(mask.data[static_cast<size_t>(y) * mask.width + static_cast<size_t>(x)]) * (1.0f / 255.0f); } };
		const float top{ at(x0, y0) + (at(x1, y0) - at(x0, y0)) * tx };
		const float bottom{ at(x0, y1) + (at(x1, y1) - at(x0, y1)) * tx };
		return top + (bottom - top) * ty;
	}

	float TerrainBrushMaskWeight(const TerrainBrushMask& mask, const TerrainBrushShape shape, const float rotation, const float patternScale,
		const float radius, const float dx, const float dz, const float x, const float z) noexcept
	{
		if (shape == TerrainBrushShape::Circle || !mask.IsValid()) return 1.0f;
		const float c{ std::cos(rotation) }, s{ std::sin(rotation) };
		if (shape == TerrainBrushShape::Alpha)
		{
			if (radius <= 0.0f) return 0.0f;
			const float lx{ dx * c + dz * s }, lz{ dz * c - dx * s };
			const float u{ lx / (2.0f * radius) + 0.5f }, v{ lz / (2.0f * radius) + 0.5f };
			if (u < 0.0f || u > 1.0f || v < 0.0f || v > 1.0f) return 0.0f;
			return TerrainBrushMaskSample(mask, u, v);
		}
		const float inv{ patternScale > 0.0f ? 1.0f / patternScale : 0.0f };
		const float px{ (x * c + z * s) * inv }, pz{ (z * c - x * s) * inv };
		return TerrainBrushMaskSample(mask, px - std::floor(px), pz - std::floor(pz));
	}

	int32_t TerrainBrushSmoothRadiusFor(const float brushRadius, const float spacing) noexcept
	{
		if (spacing <= 0.0f)
		{
			return 1;
		}
		const float samples{ brushRadius * 0.25f / spacing + 0.5f };
		return std::clamp(static_cast<int32_t>(samples), 1, kTerrainBrushSmoothRadiusMax);
	}

	bool TerrainBrushSmoothMean(const float* const* composedNeighborhood, const int32_t i, const int32_t j, const int32_t smoothRadius, float& outMean) noexcept
	{
		constexpr int32_t n{ static_cast<int32_t>(kTerrainSamplesPerNode) };
		constexpr int32_t quads{ n - 1 };
		if (composedNeighborhood == nullptr || composedNeighborhood[4] == nullptr)
		{
			return false;
		}
		float sum{ 0.0f };
		float count{ 0.0f };
		for (int32_t oz = -smoothRadius; oz <= smoothRadius; ++oz)
		{
			for (int32_t ox = -smoothRadius; ox <= smoothRadius; ++ox)
			{
				int32_t li{ i + ox }, lj{ j + oz };
				int32_t sdx{ 0 }, sdz{ 0 };
				if (li < 0) { sdx = -1; li += quads; } else if (li > quads) { sdx = 1; li -= quads; }
				if (lj < 0) { sdz = -1; lj += quads; } else if (lj > quads) { sdz = 1; lj -= quads; }
				const float* sector{ composedNeighborhood[(sdz + 1) * 3 + (sdx + 1)] };
				if (sector == nullptr)
				{
					// 隣が無い(地形の端)= 自セクタの端でクランプ。
					sector = composedNeighborhood[4];
					li = std::clamp(i + ox, 0, quads);
					lj = std::clamp(j + oz, 0, quads);
				}
				const float h{ sector[static_cast<size_t>(lj) * n + static_cast<size_t>(li)] };
				if (h >= 3.0e38f)
				{
					continue; // 穴は平均に入れない
				}
				sum = sum + h;
				count = count + 1.0f;
			}
		}
		if (count <= 0.0f)
		{
			return false;
		}
		outMean = sum / count;
		return true;
	}

	void ApplyTerrainBrushToSector(
		const TerrainBrushParams& params, const Span<const TerrainBrushStamp> stamps,
		const float sectorOriginX, const float sectorOriginZ, const float spacing,
		const float* baseHeights, int16_t* delta, const float* const* composedNeighborhood,
		const TerrainBrushMask* mask, const int16_t* strokeStartDelta)
	{
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		if (stamps.empty() || delta == nullptr || spacing <= 0.0f) return;
		const float alphaUnit{ params.heightAlpha * params.heightUnit };
		const float invAlphaUnit{ alphaUnit != 0.0f ? 1.0f / alphaUnit : 0.0f };
		const float invUnit{ params.heightUnit != 0.0f ? 1.0f / params.heightUnit : 0.0f };
		const float rate{ std::clamp(params.strength, 0.0f, 1.0f) }; // Smooth / Erase の寄せる割合
		const int32_t smoothRadius{ TerrainBrushSmoothRadiusFor(params.radius, spacing) };
		const TerrainBrushMask noMask{};
		const TerrainBrushMask& maskRef{ mask != nullptr ? *mask : noMask };
		const bool useMask{ params.shape != TerrainBrushShape::Circle && maskRef.IsValid() };
		// 蓄積上限(Raise/Lower のみ): ストローク開始時の差分 ± buildup(delta 単位)。
		const bool limit{ params.buildup > 0.0f && (params.mode == TerrainBrushMode::Raise || params.mode == TerrainBrushMode::Lower) };
		const float limitUnits{ params.buildup * invUnit };
		for (uint32_t j = 0; j < n; ++j)
		{
			const float z{ sectorOriginZ + static_cast<float>(j) * spacing };
			for (uint32_t i = 0; i < n; ++i)
			{
				const float x{ sectorOriginX + static_cast<float>(i) * spacing };
				const size_t index{ static_cast<size_t>(j) * n + i };
				const float startDelta{ static_cast<float>(delta[index]) };
				float d{ startDelta }; // Flatten は逐次、Raise/Lower は加算(どちらも float の delta 単位で持つ)
				float smoothMean{ 0.0f };
				bool smoothValid{ false };
				if (params.mode == TerrainBrushMode::Smooth)
				{
					const bool centerHole{ composedNeighborhood != nullptr && composedNeighborhood[4] != nullptr
						&& composedNeighborhood[4][index] >= 3.0e38f };
					smoothValid = !centerHole && TerrainBrushSmoothMean(composedNeighborhood,
						static_cast<int32_t>(i), static_cast<int32_t>(j), smoothRadius, smoothMean);
				}
				for (const TerrainBrushStamp& stamp : stamps)
				{
					const float dx{ x - stamp.x };
					const float dz{ z - stamp.z };
					const float distSq{ dx * dx + dz * dz };
					float w{ TerrainBrushWeightSq(distSq, params.radius, params.hardness, params.falloff) };
					if (w <= 0.0f) continue;
					if (useMask)
					{
						w = w * TerrainBrushMaskWeight(maskRef, params.shape, params.maskRotation, params.patternScale, params.radius, dx, dz, x, z);
						if (w <= 0.0f) continue;
					}
					const float k{ w * stamp.pressure };
					switch (params.mode)
					{
					case TerrainBrushMode::Raise: d = d + (params.strength * k) * invUnit; break;
					case TerrainBrushMode::Lower: d = d - (params.strength * k) * invUnit; break;
					case TerrainBrushMode::Flatten:
					{
						const float base{ baseHeights != nullptr ? baseHeights[index] : 0.0f };
						const float c{ base + alphaUnit * d };
						d = d + ((params.targetHeight - c) * k) * invAlphaUnit;
						break;
					}
					case TerrainBrushMode::Smooth:
					{
						if (smoothValid)
						{
							const float base{ baseHeights != nullptr ? baseHeights[index] : 0.0f };
							const float c{ base + alphaUnit * d };
							d = d + ((smoothMean - c) * (k * rate)) * invAlphaUnit;
						}
						break;
					}
					case TerrainBrushMode::Erase: d = d - d * (k * rate); break;
					default: break;
					}
				}
				if (limit && d != startDelta)
				{
					const float start{ strokeStartDelta != nullptr ? static_cast<float>(strokeStartDelta[index]) : startDelta };
					d = std::clamp(d, start - limitUnits, start + limitUnits);
				}
				if (d != startDelta)
				{
					// Erase は 0 方向の切り捨て(±0.5 の丸めだと ±1 が残り続ける)。ほかは「±0.5 して 0 方向へ切り捨て」。
					const float rounded{ params.mode == TerrainBrushMode::Erase ? d : d + (d >= 0.0f ? 0.5f : -0.5f) };
					const float clamped{ std::clamp(rounded, -32768.0f, 32767.0f) };
					delta[index] = static_cast<int16_t>(static_cast<int32_t>(clamped));
				}
			}
		}
	}
}
