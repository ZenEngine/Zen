#include <ZnMeshCook/MeshReduction.h>

#include <ZnCore/AssertionMacros.h>

#include <cmath>

namespace zen
{
	float EffectiveKeepTriangleRatio(const MeshReductionSettings& settings) noexcept
	{
		const float ratio{ settings.keepTriangleRatio };
		if (settings.aggregate || !std::isfinite(ratio) || ratio < kMeshReductionKeepTriangleRatioMin || ratio >= 1.0f)
		{
			return 1.0f;
		}
		return ratio;
	}

	MeshletBuildOptions MakeMeshletBuildOptions(const MeshReductionSettings& settings)
	{
		MeshletBuildOptions options{};
		if (settings.quality == MeshReductionQuality::High)
		{
			// 構成は印の列で 1 か所に持つ(計測で使ってきた列と同じものを通す = 計測した構成と製品の構成が食い違わない)。
			const bool applied{ ApplyMeshletBuildVariant(options, kMeshReductionHighPreset) };
			ZEN_ASSERT(applied);
			(void)applied;
		}
		options.aggregateGeometry = settings.aggregate;
		options.lod0KeepRatio = EffectiveKeepTriangleRatio(settings);
		return options;
	}
}
