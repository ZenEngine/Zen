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
		if (radius <= 0.0f) return 0.0f;
		const float radiusSq{ radius * radius };
		if (distanceSq >= radiusSq) return 0.0f;
		const float innerR{ radius * std::clamp(hardness, 0.0f, 0.999f) };
		const float innerSq{ innerR * innerR };
		if (distanceSq <= innerSq) return 1.0f;
		const float t{ (distanceSq - innerSq) / (radiusSq - innerSq) };
		const float s{ t * t * (3.0f - 2.0f * t) }; // smoothstep(0,1,t)
		return 1.0f - s;
	}

	void ApplyTerrainBrushToSector(
		const TerrainBrushParams& params, const Span<const TerrainBrushStamp> stamps,
		const float sectorOriginX, const float sectorOriginZ, const float spacing,
		const float* baseHeights, int16_t* delta)
	{
		constexpr uint32_t n{ kTerrainSamplesPerNode };
		if (stamps.empty() || delta == nullptr || spacing <= 0.0f) return;
		const float alphaUnit{ params.heightAlpha * params.heightUnit };
		const float invAlphaUnit{ alphaUnit != 0.0f ? 1.0f / alphaUnit : 0.0f };
		const float invUnit{ params.heightUnit != 0.0f ? 1.0f / params.heightUnit : 0.0f };
		for (uint32_t j = 0; j < n; ++j)
		{
			const float z{ sectorOriginZ + static_cast<float>(j) * spacing };
			for (uint32_t i = 0; i < n; ++i)
			{
				const float x{ sectorOriginX + static_cast<float>(i) * spacing };
				const size_t index{ static_cast<size_t>(j) * n + i };
				const float startDelta{ static_cast<float>(delta[index]) };
				float d{ startDelta }; // Flatten は逐次、Raise/Lower は加算(どちらも float の delta 単位で持つ)
				for (const TerrainBrushStamp& stamp : stamps)
				{
					const float dx{ x - stamp.x };
					const float dz{ z - stamp.z };
					const float distSq{ dx * dx + dz * dz };
					const float w{ TerrainBrushWeightSq(distSq, params.radius, params.hardness) };
					if (w <= 0.0f) continue;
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
					default: break;
					}
				}
				if (d != startDelta)
				{
					const float rounded{ d + (d >= 0.0f ? 0.5f : -0.5f) };
					const float clamped{ std::clamp(rounded, -32768.0f, 32767.0f) };
					delta[index] = static_cast<int16_t>(static_cast<int32_t>(clamped));
				}
			}
		}
	}
}
