// 決定性: このモジュールの純関数は GPU(precise)とバイト一致する契約なので、プロジェクト既定の /fp:fast を
// TU 単位で外す(縮約 FMA・再結合を禁止)。ProceduralLandscape.md §3.2/§4.3。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/EditLayerCompose.h>
#include <algorithm>
#include <cfloat>

namespace zen
{
	float ComposeTerrainEditLayerHeight(const float baseHeight, const Span<const TerrainEditLayerInput> layers, const size_t texelIndex) noexcept
	{
		if (baseHeight >= FLT_MAX)
		{
			return baseHeight; // 穴は穴のまま
		}
		float h{ baseHeight };
		for (const TerrainEditLayerInput& layer : layers)
		{
			if (!layer.visible || layer.heightDelta == nullptr)
			{
				continue;
			}
			// (alpha × unit) を先に確定し delta を掛けてから加算(GPU CS と同じ順序・FMA なし = precise)。
			const float scale{ layer.heightAlpha * layer.heightUnit };
			const float contribution{ scale * static_cast<float>(layer.heightDelta[texelIndex]) };
			h = h + contribution;
		}
		return h;
	}

	uint8_t ComposeTerrainEditLayerMaterialId(const uint8_t baseId, const Span<const TerrainEditLayerInput> layers, const size_t texelIndex) noexcept
	{
		uint8_t id{ baseId };
		for (const TerrainEditLayerInput& layer : layers)
		{
			if (!layer.visible || layer.materialId == nullptr)
			{
				continue;
			}
			const uint32_t weight{ layer.materialWeight != nullptr ? layer.materialWeight[texelIndex] : 255u };
			// 整数で判定(weight × alpha を 0..255 に丸める。GPU と同じ式)。
			const float scaled{ static_cast<float>(weight) * std::clamp(layer.weightAlpha, 0.0f, 1.0f) };
			const uint32_t effective{ static_cast<uint32_t>(scaled + 0.5f) };
			if (effective >= kTerrainEditLayerWeightThreshold)
			{
				id = layer.materialId[texelIndex];
			}
		}
		return id;
	}

	void ComposeTerrainEditLayersRect(
		const float* baseHeights, const uint8_t* baseIds, const uint32_t width, const uint32_t height,
		const Span<const TerrainEditLayerInput> layers, const uint32_t x0, const uint32_t z0, uint32_t x1, uint32_t z1,
		float* outHeights, uint8_t* outIds)
	{
		x1 = (std::min)(x1, width);
		z1 = (std::min)(z1, height);
		for (uint32_t z = z0; z < z1; ++z)
		{
			for (uint32_t x = x0; x < x1; ++x)
			{
				const size_t i{ static_cast<size_t>(z) * width + x };
				if (outHeights != nullptr)
				{
					outHeights[i] = ComposeTerrainEditLayerHeight(baseHeights[i], layers, i);
				}
				if (outIds != nullptr)
				{
					outIds[i] = ComposeTerrainEditLayerMaterialId(baseIds != nullptr ? baseIds[i] : 0u, layers, i);
				}
			}
		}
	}

	void ComposeTerrainEditLayers(
		const float* baseHeights, const uint8_t* baseIds, const uint32_t width, const uint32_t height,
		const Span<const TerrainEditLayerInput> layers, float* outHeights, uint8_t* outIds)
	{
		ComposeTerrainEditLayersRect(baseHeights, baseIds, width, height, layers, 0, 0, width, height, outHeights, outIds);
	}
}
