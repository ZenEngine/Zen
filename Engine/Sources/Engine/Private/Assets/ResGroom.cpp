#include <ZnEngine/Assets/ResGroom.h>
#include <ZnEngine/Engine.products.generated.h> // ProductTraits<GroomProduct>
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Logging/Log.h>
#include <cmath>
#include <optional>
#include <utility>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogGroom, Info, All);

		/** 壊れた product の理由をログに残して false を返す(黙って失敗しない)。 */
		[[nodiscard]] bool Reject(const char8_t* reason)
		{
			ZEN_LOG(LogGroom, Error, u8"Groom: product が壊れています({Reason})。再 cook が必要です", reason);
			return false;
		}
	}

	bool ResGroom::LoadProduct(ResourceLoadContext& ctx)
	{
		return LoadFromBlob(std::move(ctx.payload));
	}

	bool ResGroom::LoadFromBlob(ProductStorage&& blob)
	{
		// payload = ZPRB(GroomProduct)。version 不一致・破損は Open/Resolve 失敗 = 再 cook 対象。
		const std::optional<ProductView<GroomProduct>> view{ ProductView<GroomProduct>::Open(blob.Bytes()) };
		if (!view)
		{
			return false;
		}
		const GroomProduct& root{ view->Root() };
		Span<const GroomProductPoint> points[kGroomProductVertexLodCount]{};
		Span<const GroomProductStrand> strands{};
		Span<const GroomProductCluster> clusters{};
		Span<const uint32_t> guides{};
		if (!ResolveInto(*view, root.points0, points[0]) || !ResolveInto(*view, root.points1, points[1])
			|| !ResolveInto(*view, root.points2, points[2]) || !ResolveInto(*view, root.strands, strands)
			|| !ResolveInto(*view, root.clusters, clusters) || !ResolveInto(*view, root.guides, guides))
		{
			return false;
		}

		// ---- 整合の検証。ここを通ったものは、描画側・シミュレーション側が無検査で読む。 ----
		if (strands.empty() || clusters.empty())
		{
			return Reject(u8"ストランドまたはクラスタが空");
		}
		if (strands.size() > kGroomProductMaxStrands || points[0].size() > kGroomProductMaxPoints)
		{
			return Reject(u8"本数または点数が上限を超えている");
		}
		if (clusters.size() > 0xFFFFu || guides.size() >= kGroomProductNoGuide)
		{
			return Reject(u8"クラスタまたはガイドの数が番号の幅を超えている");
		}
		if (!std::isfinite(root.maxRadius) || !(root.maxRadius > 0.0f))
		{
			return Reject(u8"最大半径が正の有限値ではない");
		}

		// クラスタはストランドを隙間なく・重なりなく覆う。
		uint32_t expectedFirst{ 0 };
		for (const GroomProductCluster& cluster : clusters)
		{
			if (cluster.firstStrand != expectedFirst || cluster.strandCount == 0
				|| static_cast<size_t>(cluster.firstStrand) + cluster.strandCount > strands.size())
			{
				return Reject(u8"クラスタのストランド範囲が不正");
			}
			const float bounds[]{ cluster.boundsMinX, cluster.boundsMinY, cluster.boundsMinZ,
				cluster.boundsMaxX, cluster.boundsMaxY, cluster.boundsMaxZ, cluster.maxLength };
			for (const float value : bounds)
			{
				if (!std::isfinite(value))
				{
					return Reject(u8"クラスタの境界が有限値ではない");
				}
			}
			expectedFirst += cluster.strandCount;
		}
		if (expectedFirst != strands.size())
		{
			return Reject(u8"クラスタがストランド全体を覆っていない");
		}

		for (uint32_t clusterIndex{ 0 }; clusterIndex < static_cast<uint32_t>(clusters.size()); ++clusterIndex)
		{
			const GroomProductCluster& cluster{ clusters[clusterIndex] };
			for (uint32_t i{ 0 }; i < cluster.strandCount; ++i)
			{
				const GroomProductStrand& strand{ strands[cluster.firstStrand + i] };
				if (strand.cluster != clusterIndex)
				{
					return Reject(u8"ストランドのクラスタ番号が並びと一致しない");
				}
				const uint32_t offsets[kGroomProductVertexLodCount]{ strand.pointOffset0, strand.pointOffset1, strand.pointOffset2 };
				const uint8_t counts[kGroomProductVertexLodCount]{ strand.pointCount0, strand.pointCount1, strand.pointCount2 };
				for (uint32_t lod{ 0 }; lod < kGroomProductVertexLodCount; ++lod)
				{
					if (counts[lod] < 2 || static_cast<size_t>(offsets[lod]) + counts[lod] > points[lod].size())
					{
						return Reject(u8"ストランドの点の範囲が不正");
					}
					if (lod > 0 && counts[lod] > counts[lod - 1])
					{
						return Reject(u8"粗い LOD の点数が細かい LOD より多い");
					}
				}
				if (!std::isfinite(strand.length) || strand.length < 0.0f)
				{
					return Reject(u8"ストランドの長さが不正");
				}
				const uint16_t guideRefs[]{ strand.guide0, strand.guide1, strand.guide2 };
				const uint8_t guideWeights[]{ strand.guideWeight0, strand.guideWeight1, strand.guideWeight2 };
				uint32_t weightSum{ 0 };
				for (uint32_t k{ 0 }; k < 3; ++k)
				{
					if (guideRefs[k] == kGroomProductNoGuide)
					{
						if (guideWeights[k] != 0)
						{
							return Reject(u8"無いガイドに重みが付いている");
						}
						continue;
					}
					if (guideRefs[k] >= guides.size())
					{
						return Reject(u8"ガイド番号が範囲外");
					}
					weightSum += guideWeights[k];
				}
				// ガイドを 1 本も持たない product(ガイド無しで cook したもの)は重み 0 を許す。持つなら和は 255。
				if (weightSum != 255u && !(weightSum == 0u && guideRefs[0] == kGroomProductNoGuide))
				{
					return Reject(u8"ガイドの重みの和が 255 ではない");
				}
			}
		}
		for (const uint32_t guideStrand : guides)
		{
			if (guideStrand >= strands.size())
			{
				return Reject(u8"ガイドのストランド番号が範囲外");
			}
		}

		// view は blob の中を指す。blob の実体は move しても同じ場所にある(ProductStorage は確保した領域を持ち回す)。
		_root = &root;
		for (uint32_t lod{ 0 }; lod < kGroomProductVertexLodCount; ++lod)
		{
			_points[lod] = points[lod];
		}
		_strands = strands;
		_clusters = clusters;
		_guides = guides;
		AdoptProduct(std::move(blob));
		return true;
	}
}
