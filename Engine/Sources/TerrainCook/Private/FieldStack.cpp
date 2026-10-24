// 決定性: 差分更新 == 全体更新(バイト一致)の契約。/fp:fast を TU 単位で外す(WorldDataBuild / TopographyBuild と同じ)。
#pragma float_control(precise, on)
#pragma fp_contract(off)
#include <ZnTerrainCook/FieldStack.h>
#include <algorithm>
#include <cfloat>

namespace zen
{
	namespace
	{
		[[nodiscard]] TerrainWorldDataRect FieldRectOrAll(const TerrainWorldDataRect& rect, uint32_t width, uint32_t height) noexcept
		{
			if (rect.Empty())
			{
				return TerrainWorldDataRect{ 0, 0, width, height };
			}
			return TerrainWorldDataRect{ (std::min)(rect.x0, width), (std::min)(rect.z0, height), (std::min)(rect.x1, width), (std::min)(rect.z1, height) };
		}
	}

	void ComposeTerrainFieldPaintRow(const TerrainFieldKind kind, const uint8_t* const target, const uint8_t* const strength,
		const uint32_t width, const uint32_t height, const TerrainWorldDataRect& rect, uint8_t* const field)
	{
		if (strength == nullptr || target == nullptr || field == nullptr)
		{
			return;
		}
		const TerrainWorldDataRect r{ FieldRectOrAll(rect, width, height) };
		for (uint32_t z = r.z0; z < r.z1; ++z)
		{
			for (uint32_t x = r.x0; x < r.x1; ++x)
			{
				const size_t i{ static_cast<size_t>(z) * width + x };
				field[i] = ComposeTerrainFieldTexel(kind, field[i], target[i], strength[i]);
			}
		}
	}

	uint8_t EvaluateTerrainFieldReference(const float source, const TerrainFieldReferenceParams& params) noexcept
	{
		float t{};
		const float span{ params.inMax - params.inMin };
		if (span == 0.0f)
		{
			t = source >= params.inMin ? 1.0f : 0.0f;
		}
		else
		{
			t = std::clamp((source - params.inMin) / span, 0.0f, 1.0f);
		}
		const float v{ std::clamp(params.outMin + (params.outMax - params.outMin) * t, 0.0f, 1.0f) };
		return static_cast<uint8_t>(v * 255.0f + 0.5f);
	}

	void ComposeTerrainFieldReferenceRow(const TerrainFieldKind kind, const float* const source, const TerrainFieldReferenceParams& params,
		const uint32_t width, const uint32_t height, const TerrainWorldDataRect& rect, uint8_t* const field)
	{
		if (source == nullptr || field == nullptr)
		{
			return;
		}
		const TerrainWorldDataRect r{ FieldRectOrAll(rect, width, height) };
		for (uint32_t z = r.z0; z < r.z1; ++z)
		{
			for (uint32_t x = r.x0; x < r.x1; ++x)
			{
				const size_t i{ static_cast<size_t>(z) * width + x };
				const float s{ source[i] };
				if (s >= FLT_MAX)
				{
					continue; // 穴 = 下の値のまま
				}
				field[i] = ComposeTerrainFieldTexel(kind, field[i], EvaluateTerrainFieldReference(s, params), 255u);
			}
		}
	}
}
