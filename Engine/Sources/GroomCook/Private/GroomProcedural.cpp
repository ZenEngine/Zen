#include <ZnGroomCook/GroomCook.h>
#include <ZnCore/Math/MathUtility.h>
#include <ZnCore/Math/RandomStream.h>
#include <algorithm>
#include <cmath>

namespace zen
{
	GroomSource GenerateProceduralGroom(const ProceduralGroomDesc& desc)
	{
		GroomSource source{};
		const uint32_t strandCount{ desc.strandCount };
		const uint32_t pointsPerStrand{ (std::max)(desc.pointsPerStrand, 2u) };
		source.positions.reserve(static_cast<size_t>(strandCount) * pointsPerStrand);
		source.radii.reserve(static_cast<size_t>(strandCount) * pointsPerStrand);
		source.strands.reserve(strandCount);

		const RandomStream base{ desc.seed };
		for (uint32_t strandIndex{ 0 }; strandIndex < strandCount; ++strandIndex)
		{
			// ストランドごとに派生ストリームを使う(本数を変えても、同じ番号のストランドは同じ形)。
			RandomStream random{ base.Derive(static_cast<uint64_t>(strandIndex)) };

			// 根 = 球面上の一様な点。向き = 外向きの法線。
			const float z{ random.NextFloat(-1.0f, 1.0f) };
			const float phi{ random.NextFloat(0.0f, Math::TwoPi) };
			const float ring{ std::sqrt((std::max)(1.0f - z * z, 0.0f)) };
			const Vector3f normal{ ring * std::cos(phi), z, ring * std::sin(phi) };
			const Vector3f root{ normal * desc.sphereRadius };

			// 巻きの基底(法線に垂直な 2 軸)。
			const Vector3f helper{ std::abs(normal.GetY()) < 0.9f ? Vector3f{ 0.0f, 1.0f, 0.0f } : Vector3f{ 1.0f, 0.0f, 0.0f } };
			const Vector3f tangent{ Vector3f::Cross(helper, normal).NormalizedOr(Vector3f{ 1.0f, 0.0f, 0.0f }) };
			const Vector3f bitangent{ Vector3f::Cross(normal, tangent) };

			const float jitter{ std::clamp(desc.lengthJitter, 0.0f, 1.0f) };
			const float length{ desc.length * (1.0f + random.NextFloat(-jitter, jitter)) };
			const float curlPhase{ random.NextFloat(0.0f, Math::TwoPi) };

			GroomSourceStrand strand{};
			strand.firstPoint = static_cast<uint32_t>(source.positions.size());
			strand.pointCount = pointsPerStrand;
			strand.rootU = phi / Math::TwoPi;
			strand.rootV = z * 0.5f + 0.5f;
			strand.group = 0;
			for (uint32_t pointIndex{ 0 }; pointIndex < pointsPerStrand; ++pointIndex)
			{
				const float t{ static_cast<float>(pointIndex) / static_cast<float>(pointsPerStrand - 1) };
				const float angle{ curlPhase + t * desc.curlTurns * Math::TwoPi };
				// 巻きの振幅は根で 0(根は頭皮に固定)、先へ向かって増える。
				const float curl{ desc.curl * t };
				Vector3f position{ root + normal * (length * t)
					+ tangent * (curl * std::cos(angle)) + bitangent * (curl * std::sin(angle)) };
				// 先ほど下へ垂れる(t² で増える)。
				position += Vector3f{ 0.0f, -desc.gravity * length * t * t, 0.0f };
				source.positions.push_back(position);
				source.radii.push_back(desc.rootRadius + (desc.tipRadius - desc.rootRadius) * t);
			}
			source.strands.push_back(strand);
		}
		return source;
	}
}
