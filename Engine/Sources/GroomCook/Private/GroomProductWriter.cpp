#include <ZnGroomCook/GroomProductWriter.h>
#include <ZnEngine/Assets/Products/GroomProduct.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<GroomProduct>
#include <ZnAsset/ProductBlob.h>

namespace zen
{
	// cook 側の型(配列を持つ)と product の型(番号付きの欄)は別物。ここが唯一の写し場所なので、数が食い違ったら気づけるようにしておく。
	static_assert(kGroomVertexLodCount == kGroomProductVertexLodCount);
	static_assert(kGroomVertexLodCount == 3 && kGroomGuidesPerStrand == 3, "product の欄は 3 段・3 本で固定");
	static_assert(kGroomMaxPoints == kGroomProductMaxPoints && kGroomMaxStrands == kGroomProductMaxStrands);
	static_assert(kGroomNoGuide == kGroomProductNoGuide);
	static_assert(sizeof(GroomProductPoint) == sizeof(GroomPackedPoint));
	static_assert(sizeof(GroomProductStrand) == sizeof(GroomStrand));

	std::vector<std::byte> BuildGroomProductBlob(const GroomCooked& cooked)
	{
		ProductBlobBuilder<GroomProduct> builder{};

		std::vector<GroomProductPoint> points{};
		ProductSpan<GroomProductPoint> pointSpans[kGroomVertexLodCount]{};
		for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
		{
			points.clear();
			points.reserve(cooked.points[lod].size());
			for (const GroomPackedPoint& source : cooked.points[lod])
			{
				GroomProductPoint point{};
				point.x = source.x;
				point.y = source.y;
				point.z = source.z;
				point.radius = source.radius;
				point.u = source.u;
				points.push_back(point);
			}
			pointSpans[lod] = builder.Append(Span<const GroomProductPoint>{ points.data(), points.size() });
		}

		std::vector<GroomProductStrand> strands{};
		strands.reserve(cooked.strands.size());
		for (const GroomStrand& source : cooked.strands)
		{
			GroomProductStrand strand{};
			strand.pointOffset0 = source.pointOffset[0];
			strand.pointOffset1 = source.pointOffset[1];
			strand.pointOffset2 = source.pointOffset[2];
			strand.length = source.length;
			strand.rootU = source.rootU;
			strand.rootV = source.rootV;
			strand.cluster = source.cluster;
			strand.seed = source.seed;
			strand.guide0 = source.guide[0];
			strand.guide1 = source.guide[1];
			strand.guide2 = source.guide[2];
			strand.guideWeight0 = source.guideWeight[0];
			strand.guideWeight1 = source.guideWeight[1];
			strand.guideWeight2 = source.guideWeight[2];
			strand.pointCount0 = source.pointCount[0];
			strand.pointCount1 = source.pointCount[1];
			strand.pointCount2 = source.pointCount[2];
			strand.group = source.group;
			strands.push_back(strand);
		}

		std::vector<GroomProductCluster> clusters{};
		clusters.reserve(cooked.clusters.size());
		for (const GroomCluster& source : cooked.clusters)
		{
			GroomProductCluster cluster{};
			cluster.boundsMinX = source.boundsMin.GetX();
			cluster.boundsMinY = source.boundsMin.GetY();
			cluster.boundsMinZ = source.boundsMin.GetZ();
			cluster.boundsMaxX = source.boundsMax.GetX();
			cluster.boundsMaxY = source.boundsMax.GetY();
			cluster.boundsMaxZ = source.boundsMax.GetZ();
			cluster.rootCenterX = source.rootCenter.GetX();
			cluster.rootCenterY = source.rootCenter.GetY();
			cluster.rootCenterZ = source.rootCenter.GetZ();
			cluster.maxLength = source.maxLength;
			cluster.firstStrand = source.firstStrand;
			cluster.strandCount = source.strandCount;
			clusters.push_back(cluster);
		}

		const ProductSpan<GroomProductStrand> strandSpan{ builder.Append(Span<const GroomProductStrand>{ strands.data(), strands.size() }) };
		const ProductSpan<GroomProductCluster> clusterSpan{ builder.Append(Span<const GroomProductCluster>{ clusters.data(), clusters.size() }) };
		const ProductSpan<uint32_t> guideSpan{ builder.Append(Span<const uint32_t>{ cooked.guides.data(), cooked.guides.size() }) };

		// Append は内部の領域を伸ばすので、root への代入は全部の Append の後で行う。
		GroomProduct& root{ builder.Root() };
		root.points0 = pointSpans[0];
		root.points1 = pointSpans[1];
		root.points2 = pointSpans[2];
		root.strands = strandSpan;
		root.clusters = clusterSpan;
		root.guides = guideSpan;
		root.maxRadius = cooked.maxRadius;
		root.boundsMinX = cooked.boundsMin.GetX();
		root.boundsMinY = cooked.boundsMin.GetY();
		root.boundsMinZ = cooked.boundsMin.GetZ();
		root.boundsMaxX = cooked.boundsMax.GetX();
		root.boundsMaxY = cooked.boundsMax.GetY();
		root.boundsMaxZ = cooked.boundsMax.GetZ();
		return builder.Finish();
	}
}
