#include <ZnGroomCook/GroomCook.h>
#include <ZnCore/Math/RandomStream.h>
#include <algorithm>
#include <cmath>
#include <limits>
#include <numeric>

namespace zen
{
	namespace
	{
		/** 点 p から線分 [a, b] までの距離の 2 乗。 */
		[[nodiscard]] float DistanceSquaredToSegment(const Vector3f& p, const Vector3f& a, const Vector3f& b) noexcept
		{
			const Vector3f ab{ b - a };
			const float lengthSquared{ ab.LengthSquared() };
			if (lengthSquared <= 0.0f)
			{
				return Vector3f::DistanceSquared(p, a);
			}
			const float t{ std::clamp(Vector3f::Dot(p - a, ab) / lengthSquared, 0.0f, 1.0f) };
			return Vector3f::DistanceSquared(p, a + ab * t);
		}

		/** 区間 (first, last) の内側で、弦 [first, last] から最も遠い点(同点は番号の小さい方)。内側に点が無ければ index = first。 */
		struct Farthest final
		{
			uint32_t index{ 0 };
			float distanceSquared{ 0.0f };
		};
		[[nodiscard]] Farthest FindFarthest(const Span<const Vector3f> points, const uint32_t first, const uint32_t last) noexcept
		{
			Farthest result{ .index = first, .distanceSquared = -1.0f };
			for (uint32_t i{ first + 1 }; i < last; ++i)
			{
				const float d{ DistanceSquaredToSegment(points[i], points[first], points[last]) };
				if (d > result.distanceSquared)
				{
					result = Farthest{ .index = i, .distanceSquared = d };
				}
			}
			return result;
		}

		[[nodiscard]] bool IsFinite(const Vector3f& v) noexcept
		{
			return std::isfinite(v.GetX()) && std::isfinite(v.GetY()) && std::isfinite(v.GetZ());
		}

		[[nodiscard]] uint16_t QuantizeUnit16(const float value) noexcept
		{
			return static_cast<uint16_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 65535.0f));
		}

		[[nodiscard]] uint8_t QuantizeUnit8(const float value) noexcept
		{
			return static_cast<uint8_t>(std::lround(std::clamp(value, 0.0f, 1.0f) * 255.0f));
		}

		[[nodiscard]] GroomCookResult Fail(const char8_t* message)
		{
			GroomCookResult result{};
			result.ok = false;
			result.error = String{ message };
			return result;
		}

		/** cook 中のストランド(並べ替え前)。 */
		struct WorkStrand final
		{
			uint32_t sourceIndex{ 0 };
			std::array<std::vector<uint32_t>, kGroomVertexLodCount> pointIndices{}; // ソースの点番号(昇順)
			float length{ 0.0f };
			uint32_t cell{ 0 };
		};
	}

	void RankStrandPoints(const Span<const Vector3f> points, std::vector<uint32_t>& outOrder, std::vector<float>& outErrors)
	{
		outOrder.clear();
		outErrors.clear();
		const uint32_t count{ static_cast<uint32_t>(points.size()) };
		if (count == 0)
		{
			return;
		}
		if (count == 1)
		{
			outOrder.push_back(0);
			outErrors.push_back(0.0f);
			return;
		}

		// 区間の集合から、弦から最も遠い点を持つ区間を選んで割る、を繰り返す。
		struct Segment final
		{
			uint32_t first{ 0 };
			uint32_t last{ 0 };
			Farthest farthest{};
		};
		std::vector<Segment> segments{};
		segments.reserve(count);
		segments.push_back(Segment{ .first = 0, .last = count - 1, .farthest = FindFarthest(points, 0, count - 1) });

		const auto currentError = [&segments]() noexcept
		{
			float worst{ 0.0f };
			for (const Segment& segment : segments)
			{
				worst = (std::max)(worst, segment.farthest.distanceSquared);
			}
			return std::sqrt((std::max)(worst, 0.0f));
		};

		outOrder.reserve(count);
		outErrors.reserve(count);
		outOrder.push_back(0);
		outOrder.push_back(count - 1);
		const float endpointError{ currentError() };
		outErrors.push_back(endpointError); // 1 点では近似にならないので、両端だけのときの誤差を入れておく
		outErrors.push_back(endpointError);

		while (outOrder.size() < count)
		{
			// 最も遠い点を持つ区間(同点は first の小さい方 = 決定的)。内側に点が無い区間(距離 < 0)は選ばない。
			size_t best{ segments.size() };
			for (size_t i{ 0 }; i < segments.size(); ++i)
			{
				const Segment& segment{ segments[i] };
				if (segment.farthest.distanceSquared < 0.0f)
				{
					continue;
				}
				if (best == segments.size()
					|| segment.farthest.distanceSquared > segments[best].farthest.distanceSquared
					|| (segment.farthest.distanceSquared == segments[best].farthest.distanceSquared && segment.first < segments[best].first))
				{
					best = i;
				}
			}
			if (best == segments.size())
			{
				break; // 割れる区間が無い(全点を使い切った)
			}
			const Segment split{ segments[best] };
			const uint32_t middle{ split.farthest.index };
			segments[best] = Segment{ .first = split.first, .last = middle, .farthest = FindFarthest(points, split.first, middle) };
			segments.push_back(Segment{ .first = middle, .last = split.last, .farthest = FindFarthest(points, middle, split.last) });
			outOrder.push_back(middle);
			outErrors.push_back(currentError());
		}
	}

	Vector3f UnpackGroomPosition(const GroomPackedPoint& point, const GroomCluster& cluster) noexcept
	{
		const Vector3f extent{ cluster.boundsMax - cluster.boundsMin };
		return cluster.boundsMin + Vector3f{
			extent.GetX() * (static_cast<float>(point.x) / 65535.0f),
			extent.GetY() * (static_cast<float>(point.y) / 65535.0f),
			extent.GetZ() * (static_cast<float>(point.z) / 65535.0f) };
	}

	float UnpackGroomRadius(const GroomPackedPoint& point, const float maxRadius) noexcept
	{
		return maxRadius * (static_cast<float>(point.radius) / 255.0f);
	}

	GroomCookResult CookGroom(const GroomSource& source, const GroomCookSettings& settings)
	{
		//---- 入力の検証(黙って進まない) ----
		const uint32_t sourceStrandCount{ static_cast<uint32_t>(source.strands.size()) };
		if (sourceStrandCount == 0)
		{
			return Fail(u8"グルームにストランドがありません");
		}
		if (source.strands.size() > kGroomMaxStrands)
		{
			return Fail(u8"ストランドの本数が上限(20 万本)を超えています");
		}
		if (source.radii.size() != source.positions.size())
		{
			return Fail(u8"点の位置と半径の数が一致しません");
		}
		for (const GroomSourceStrand& strand : source.strands)
		{
			if (strand.pointCount < 2)
			{
				return Fail(u8"点が 2 個未満のストランドがあります");
			}
			if (static_cast<size_t>(strand.firstPoint) + strand.pointCount > source.positions.size())
			{
				return Fail(u8"ストランドの点の範囲が点バッファを超えています");
			}
		}
		float maxRadius{ 0.0f };
		for (size_t i{ 0 }; i < source.positions.size(); ++i)
		{
			if (!IsFinite(source.positions[i]) || !std::isfinite(source.radii[i]) || source.radii[i] < 0.0f)
			{
				return Fail(u8"点の位置または半径が有限の値ではありません");
			}
			maxRadius = (std::max)(maxRadius, source.radii[i]);
		}
		if (!(maxRadius > 0.0f))
		{
			return Fail(u8"半径がすべて 0 です(幅の無い髪は描けません)");
		}

		//---- 頂点 LOD: ストランドごとに点を寄与順に並べ、3 段ぶんの点を選ぶ ----
		std::vector<WorkStrand> work(sourceStrandCount);
		std::vector<uint32_t> order{};
		std::vector<float> errors{};
		const float tolerance{ (std::max)(settings.lod0Tolerance, 0.0f) };
		uint64_t lod0PointTotal{ 0 };
		for (uint32_t strandIndex{ 0 }; strandIndex < sourceStrandCount; ++strandIndex)
		{
			const GroomSourceStrand& strand{ source.strands[strandIndex] };
			const Span<const Vector3f> points{ source.positions.data() + strand.firstPoint, strand.pointCount };
			RankStrandPoints(points, order, errors);

			// LOD0 = 許容誤差に収まる最小の点数(2 以上・上限 kGroomMaxPointsPerStrand)。
			uint32_t lod0Count{ static_cast<uint32_t>(order.size()) };
			for (uint32_t k{ 2 }; k <= static_cast<uint32_t>(order.size()); ++k)
			{
				if (errors[k - 1] <= tolerance)
				{
					lod0Count = k;
					break;
				}
			}
			lod0Count = (std::min)(lod0Count, kGroomMaxPointsPerStrand);
			const uint32_t counts[kGroomVertexLodCount]{
				lod0Count,
				(std::max)(2u, (lod0Count + 1) / 2),
				(std::max)(2u, (lod0Count + 3) / 4) };

			WorkStrand& out{ work[strandIndex] };
			out.sourceIndex = strandIndex;
			for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
			{
				// 寄与順の先頭 k 個 = どの段も LOD0 の部分集合。番号順(根 → 先)に並べ直す。
				out.pointIndices[lod].assign(order.begin(), order.begin() + counts[lod]);
				std::sort(out.pointIndices[lod].begin(), out.pointIndices[lod].end());
			}
			for (uint32_t i{ 1 }; i < strand.pointCount; ++i)
			{
				out.length += Vector3f::Distance(points[i - 1], points[i]);
			}
			lod0PointTotal += lod0Count;
		}
		if (lod0PointTotal > kGroomMaxPoints)
		{
			return Fail(u8"点の総数(LOD0)が上限(400 万点)を超えています。許容誤差を上げるか本数を減らしてください");
		}

		//---- クラスタ: 根の位置の格子 ----
		Vector3f rootMin{ std::numeric_limits<float>::max() };
		Vector3f rootMax{ std::numeric_limits<float>::lowest() };
		for (const GroomSourceStrand& strand : source.strands)
		{
			const Vector3f& root{ source.positions[strand.firstPoint] };
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				rootMin[axis] = (std::min)(rootMin[axis], root[axis]);
				rootMax[axis] = (std::max)(rootMax[axis], root[axis]);
			}
		}
		// 根は面(頭皮)の上に並ぶので、空でない升の数は「1 辺の升数の 2 乗」程度になる。目標のクラスタ数からその 1 辺を決める。
		const uint32_t targetPerCluster{ (std::max)(settings.targetStrandsPerCluster, 1u) };
		const uint32_t targetClusters{ (sourceStrandCount + targetPerCluster - 1) / targetPerCluster };
		const uint32_t gridSize{ std::clamp(static_cast<uint32_t>(std::ceil(std::sqrt(static_cast<float>(targetClusters)))), 1u, 64u) };
		const Vector3f rootExtent{ rootMax - rootMin };
		for (WorkStrand& strand : work)
		{
			const Vector3f& root{ source.positions[source.strands[strand.sourceIndex].firstPoint] };
			uint32_t cell[3]{};
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				const float extent{ rootExtent[axis] };
				const float normalized{ extent > 0.0f ? (root[axis] - rootMin[axis]) / extent : 0.0f };
				cell[axis] = (std::min)(static_cast<uint32_t>(normalized * static_cast<float>(gridSize)), gridSize - 1);
			}
			strand.cell = cell[0] + gridSize * (cell[1] + gridSize * cell[2]);
		}

		// 升の番号順 → 升の中はソースの番号順(= 入力が同じなら必ず同じ並び)にしてから、升ごとに決定的な乱数順へ混ぜる。
		std::vector<uint32_t> sorted(sourceStrandCount);
		std::iota(sorted.begin(), sorted.end(), 0u);
		std::sort(sorted.begin(), sorted.end(), [&work](const uint32_t a, const uint32_t b) noexcept
			{
				return work[a].cell != work[b].cell ? work[a].cell < work[b].cell : a < b;
			});

		GroomCookResult result{};
		GroomCooked& cooked{ result.cooked };
		const RandomStream base{ settings.seed };
		for (uint32_t begin{ 0 }; begin < sourceStrandCount;)
		{
			uint32_t end{ begin };
			while (end < sourceStrandCount && work[sorted[end]].cell == work[sorted[begin]].cell)
			{
				++end;
			}
			// Fisher-Yates(升の番号から派生した列)。「先頭 k% を描く」が升の中で一様な間引きになる。
			RandomStream random{ base.Derive(static_cast<uint64_t>(work[sorted[begin]].cell)) };
			for (uint32_t i{ end - 1 }; i > begin; --i)
			{
				const uint32_t j{ begin + random.NextU32(i - begin + 1) };
				std::swap(sorted[i], sorted[j]);
			}
			GroomCluster cluster{};
			cluster.firstStrand = begin;
			cluster.strandCount = end - begin;
			cooked.clusters.push_back(cluster);
			begin = end;
		}
		if (cooked.clusters.size() > 0xFFFFu)
		{
			return Fail(u8"クラスタの数が上限(65535)を超えています");
		}

		//---- クラスタの境界(LOD0 の全点)・根の重心・最長 ----
		cooked.maxRadius = maxRadius;
		cooked.boundsMin = Vector3f{ std::numeric_limits<float>::max() };
		cooked.boundsMax = Vector3f{ std::numeric_limits<float>::lowest() };
		for (GroomCluster& cluster : cooked.clusters)
		{
			cluster.boundsMin = Vector3f{ std::numeric_limits<float>::max() };
			cluster.boundsMax = Vector3f{ std::numeric_limits<float>::lowest() };
			Vector3f rootSum{ 0.0f };
			for (uint32_t i{ 0 }; i < cluster.strandCount; ++i)
			{
				const WorkStrand& strand{ work[sorted[cluster.firstStrand + i]] };
				const GroomSourceStrand& sourceStrand{ source.strands[strand.sourceIndex] };
				for (const uint32_t pointIndex : strand.pointIndices[0])
				{
					const Vector3f& p{ source.positions[sourceStrand.firstPoint + pointIndex] };
					for (int32_t axis{ 0 }; axis < 3; ++axis)
					{
						cluster.boundsMin[axis] = (std::min)(cluster.boundsMin[axis], p[axis]);
						cluster.boundsMax[axis] = (std::max)(cluster.boundsMax[axis], p[axis]);
					}
				}
				rootSum += source.positions[sourceStrand.firstPoint];
				cluster.maxLength = (std::max)(cluster.maxLength, strand.length);
			}
			cluster.rootCenter = rootSum / static_cast<float>(cluster.strandCount);
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				cooked.boundsMin[axis] = (std::min)(cooked.boundsMin[axis], cluster.boundsMin[axis]);
				cooked.boundsMax[axis] = (std::max)(cooked.boundsMax[axis], cluster.boundsMax[axis]);
			}
		}

		//---- ストランド表と点(量子化) ----
		cooked.strands.resize(sourceStrandCount);
		const RandomStream seedBase{ base.Derive(u8"StrandSeed") };
		for (uint32_t clusterIndex{ 0 }; clusterIndex < static_cast<uint32_t>(cooked.clusters.size()); ++clusterIndex)
		{
			const GroomCluster& cluster{ cooked.clusters[clusterIndex] };
			const Vector3f extent{ cluster.boundsMax - cluster.boundsMin };
			for (uint32_t i{ 0 }; i < cluster.strandCount; ++i)
			{
				const uint32_t strandSlot{ cluster.firstStrand + i };
				const WorkStrand& strand{ work[sorted[strandSlot]] };
				const GroomSourceStrand& sourceStrand{ source.strands[strand.sourceIndex] };

				// 点ごとの u(根 0 → 先 1)= ソースの折れ線に沿った長さの比。
				std::vector<float> arc(sourceStrand.pointCount, 0.0f);
				for (uint32_t p{ 1 }; p < sourceStrand.pointCount; ++p)
				{
					arc[p] = arc[p - 1] + Vector3f::Distance(
						source.positions[sourceStrand.firstPoint + p - 1], source.positions[sourceStrand.firstPoint + p]);
				}

				GroomStrand& out{ cooked.strands[strandSlot] };
				out.length = strand.length;
				out.rootU = QuantizeUnit16(sourceStrand.rootU);
				out.rootV = QuantizeUnit16(sourceStrand.rootV);
				out.cluster = static_cast<uint16_t>(clusterIndex);
				// ソースの番号から派生(並べ替えやクラスタの切り方を変えても、同じ毛は同じ乱数)。
				RandomStream strandRandom{ seedBase.Derive(static_cast<uint64_t>(strand.sourceIndex)) };
				out.seed = static_cast<uint16_t>(strandRandom.NextU32() >> 16);
				out.group = sourceStrand.group;
				for (uint32_t lod{ 0 }; lod < kGroomVertexLodCount; ++lod)
				{
					out.pointOffset[lod] = static_cast<uint32_t>(cooked.points[lod].size());
					out.pointCount[lod] = static_cast<uint8_t>(strand.pointIndices[lod].size());
					for (const uint32_t pointIndex : strand.pointIndices[lod])
					{
						const Vector3f& p{ source.positions[sourceStrand.firstPoint + pointIndex] };
						GroomPackedPoint packed{};
						packed.x = QuantizeUnit16(extent.GetX() > 0.0f ? (p.GetX() - cluster.boundsMin.GetX()) / extent.GetX() : 0.0f);
						packed.y = QuantizeUnit16(extent.GetY() > 0.0f ? (p.GetY() - cluster.boundsMin.GetY()) / extent.GetY() : 0.0f);
						packed.z = QuantizeUnit16(extent.GetZ() > 0.0f ? (p.GetZ() - cluster.boundsMin.GetZ()) / extent.GetZ() : 0.0f);
						packed.radius = QuantizeUnit8(source.radii[sourceStrand.firstPoint + pointIndex] / maxRadius);
						packed.u = QuantizeUnit8(strand.length > 0.0f ? arc[pointIndex] / strand.length : 0.0f);
						cooked.points[lod].push_back(packed);
					}
				}
			}
		}

		//---- ガイド: クラスタごとに先頭の数本(並びは乱数順なので、クラスタの中で一様な抜き取りになる) ----
		const float guideRatio{ std::clamp(settings.guideRatio, 0.0f, 1.0f) };
		std::vector<uint32_t> clusterFirstGuide(cooked.clusters.size());
		std::vector<uint32_t> clusterGuideCount(cooked.clusters.size());
		for (size_t clusterIndex{ 0 }; clusterIndex < cooked.clusters.size(); ++clusterIndex)
		{
			const GroomCluster& cluster{ cooked.clusters[clusterIndex] };
			const uint32_t guideCount{ std::clamp(
				static_cast<uint32_t>(std::lround(static_cast<float>(cluster.strandCount) * guideRatio)), 1u, cluster.strandCount) };
			clusterFirstGuide[clusterIndex] = static_cast<uint32_t>(cooked.guides.size());
			clusterGuideCount[clusterIndex] = guideCount;
			for (uint32_t i{ 0 }; i < guideCount; ++i)
			{
				cooked.guides.push_back(cluster.firstStrand + i);
			}
		}
		if (cooked.guides.size() >= kGroomNoGuide)
		{
			return Fail(u8"ガイドの本数が上限(65534)を超えています。ガイドの割合を下げてください");
		}

		// 各ストランド: 同じクラスタのガイドのうち、根が近い順に最大 3 本。重み = 距離の逆数(和 = 255)。
		const auto rootOf = [&](const uint32_t strandSlot) noexcept -> const Vector3f&
		{
			return source.positions[source.strands[work[sorted[strandSlot]].sourceIndex].firstPoint];
		};
		for (size_t clusterIndex{ 0 }; clusterIndex < cooked.clusters.size(); ++clusterIndex)
		{
			const GroomCluster& cluster{ cooked.clusters[clusterIndex] };
			const uint32_t firstGuide{ clusterFirstGuide[clusterIndex] };
			const uint32_t guideCount{ clusterGuideCount[clusterIndex] };
			for (uint32_t i{ 0 }; i < cluster.strandCount; ++i)
			{
				const uint32_t strandSlot{ cluster.firstStrand + i };
				GroomStrand& out{ cooked.strands[strandSlot] };
				if (i < guideCount)
				{
					// ガイド自身は自分に 100% 従う。
					out.guide[0] = static_cast<uint16_t>(firstGuide + i);
					out.guideWeight[0] = 255;
					continue;
				}
				// 近い順に最大 3 本(同点はガイド番号の小さい方)。
				struct Candidate final
				{
					uint32_t guide{ 0 };
					float distance{ 0.0f };
				};
				Candidate nearest[kGroomGuidesPerStrand]{};
				uint32_t nearestCount{ 0 };
				const Vector3f& root{ rootOf(strandSlot) };
				for (uint32_t g{ 0 }; g < guideCount; ++g)
				{
					const Candidate candidate{ .guide = firstGuide + g, .distance = Vector3f::Distance(root, rootOf(cooked.guides[firstGuide + g])) };
					uint32_t position{ nearestCount };
					while (position > 0 && candidate.distance < nearest[position - 1].distance)
					{
						--position;
					}
					if (position >= kGroomGuidesPerStrand)
					{
						continue;
					}
					const uint32_t last{ (std::min)(nearestCount, kGroomGuidesPerStrand - 1) };
					for (uint32_t k{ last }; k > position; --k)
					{
						nearest[k] = nearest[k - 1];
					}
					nearest[position] = candidate;
					nearestCount = (std::min)(nearestCount + 1, kGroomGuidesPerStrand);
				}

				// 重み: 1 / (距離 + 小さい値)。合計が 255 ちょうどになるように、端数は最も近いガイドへ寄せる。
				float weights[kGroomGuidesPerStrand]{};
				float weightSum{ 0.0f };
				const float epsilon{ (std::max)(cluster.maxLength, 1e-4f) * 1e-3f };
				for (uint32_t k{ 0 }; k < nearestCount; ++k)
				{
					weights[k] = 1.0f / (nearest[k].distance + epsilon);
					weightSum += weights[k];
				}
				uint32_t assigned{ 0 };
				for (uint32_t k{ 0 }; k < nearestCount; ++k)
				{
					const uint32_t weight{ static_cast<uint32_t>(std::floor(weights[k] / weightSum * 255.0f)) };
					out.guide[k] = static_cast<uint16_t>(nearest[k].guide);
					out.guideWeight[k] = static_cast<uint8_t>(weight);
					assigned += weight;
				}
				out.guideWeight[0] = static_cast<uint8_t>(out.guideWeight[0] + (255u - assigned));
			}
		}

		result.ok = true;
		return result;
	}
}
