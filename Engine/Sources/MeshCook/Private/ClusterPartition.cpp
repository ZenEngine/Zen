#include <ZnMeshCook/ClusterPartition.h>
#include <ZnMeshCook/GraphPartition.h>

#include <ZnCore/AssertionMacros.h>

#include <algorithm>
#include <cmath>
#include <cstring>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		// @thirdparty Begin - meshoptimizer partition
		// meshoptimizer 1.3 の src/partition.cpp(meshopt_partitionClusters)を基にした書き下ろし。隣接の重みに頂点の重みを掛け、
		// 共有の少ない隣接を切る点だけが違う(Docs/Design/MeshletCookQuality.md §11)。併合の順序(最小のグループから、
		// 共有 × (1/√頂点数 の和)× 球の近さ)、ヒープ、余りの空間併合は同じ。
		// Copyright (c) 2016-2026 Arseny Kapoulkine。MIT License(全文 = 同じフォルダの clusterlod.LICENSE.txt。記録 = partition.tps)。
		// 元の出典: Takio Kurita. An efficient agglomerative clustering algorithm using a heap. 1991

		constexpr int32_t kMergeDepthCutoff{ 40 }; // 壊れた入力で再帰が深くなりすぎないよう、ここから二分する

		struct ClusterAdjacency final
		{
			std::vector<uint32_t> offsets; // クラスタごとの [offsets[i], offsets[i + 1]) が隣接の範囲
			std::vector<uint32_t> clusters;
			std::vector<uint32_t> shared;  // 共有する頂点の数
			std::vector<uint32_t> weight;  // 共有する頂点の重みの和
		};

		// クラスタごとに index の重複を除いた列を作る。
		void FilterClusterIndices(std::vector<uint32_t>& data, std::vector<uint32_t>& offsets, const ClusterPartitionInput& input)
		{
			std::vector<unsigned char> used(input.vertexCount, 0);
			data.resize(input.totalIndexCount);
			offsets.resize(input.clusterCount + 1);
			size_t clusterStart{ 0 };
			size_t clusterWrite{ 0 };
			for (size_t i = 0; i < input.clusterCount; ++i)
			{
				offsets[i] = static_cast<uint32_t>(clusterWrite);
				for (size_t j = 0; j < input.clusterIndexCounts[i]; ++j)
				{
					const uint32_t v{ input.clusterIndices[clusterStart + j] };
					ZEN_ASSERT(v < input.vertexCount);
					data[clusterWrite] = v;
					clusterWrite += 1 - used[v];
					used[v] = 1;
				}
				for (size_t j = offsets[i]; j < clusterWrite; ++j)
				{
					used[data[j]] = 0;
				}
				clusterStart += input.clusterIndexCounts[i];
			}
			ZEN_ASSERT(clusterStart == input.totalIndexCount);
			data.resize(clusterWrite);
			offsets[input.clusterCount] = static_cast<uint32_t>(clusterWrite);
		}

		float ComputeClusterBounds(const uint32_t* indices, const size_t indexCount, const float* positions, const size_t stride, float* outCenter)
		{
			const size_t strideFloat{ stride / sizeof(float) };
			float center[3]{ 0.0f, 0.0f, 0.0f };
			for (size_t j = 0; j < indexCount; ++j)
			{
				const float* p{ positions + indices[j] * strideFloat };
				center[0] += p[0];
				center[1] += p[1];
				center[2] += p[2];
			}
			if (indexCount != 0)
			{
				center[0] /= static_cast<float>(indexCount);
				center[1] /= static_cast<float>(indexCount);
				center[2] /= static_cast<float>(indexCount);
			}
			float radiusSq{ 0.0f };
			for (size_t j = 0; j < indexCount; ++j)
			{
				const float* p{ positions + indices[j] * strideFloat };
				const float d2{ (p[0] - center[0]) * (p[0] - center[0]) + (p[1] - center[1]) * (p[1] - center[1]) + (p[2] - center[2]) * (p[2] - center[2]) };
				radiusSq = radiusSq < d2 ? d2 : radiusSq;
			}
			std::memcpy(outCenter, center, sizeof(center));
			return std::sqrt(radiusSq);
		}

		// 隣接(共有する頂点の数と重みの和)。共有が minSharedVertices 未満の隣接は落とす。
		void BuildClusterAdjacency(ClusterAdjacency& adjacency, const std::vector<uint32_t>& clusterIndices,
			const std::vector<uint32_t>& clusterOffsets, const ClusterPartitionInput& input)
		{
			const size_t clusterCount{ input.clusterCount };
			const size_t vertexCount{ input.vertexCount };
			// 頂点ごとに参照するクラスタの一覧。
			std::vector<uint32_t> refOffsets(vertexCount + 1, 0);
			for (size_t i = 0; i < clusterCount; ++i)
			{
				for (size_t j = clusterOffsets[i]; j < clusterOffsets[i + 1]; ++j)
				{
					++refOffsets[clusterIndices[j]];
				}
			}
			size_t totalRefs{ 0 };
			for (size_t v = 0; v < vertexCount; ++v)
			{
				const size_t count{ refOffsets[v] };
				refOffsets[v] = static_cast<uint32_t>(totalRefs);
				totalRefs += count;
			}
			std::vector<uint32_t> refData(totalRefs);
			for (size_t i = 0; i < clusterCount; ++i)
			{
				for (size_t j = clusterOffsets[i]; j < clusterOffsets[i + 1]; ++j)
				{
					refData[refOffsets[clusterIndices[j]]++] = static_cast<uint32_t>(i);
				}
			}
			// 上で refOffsets は各頂点の終わりを指すので、1 つずらして始まりに戻す。
			for (size_t v = vertexCount; v > 0; --v)
			{
				refOffsets[v] = refOffsets[v - 1];
			}
			refOffsets[0] = 0;

			std::vector<uint32_t> slots(clusterCount, 0xFFFFFFFFu);
			adjacency.offsets.assign(clusterCount + 1, 0);
			adjacency.clusters.clear();
			adjacency.shared.clear();
			adjacency.weight.clear();
			for (size_t i = 0; i < clusterCount; ++i)
			{
				const size_t begin{ adjacency.clusters.size() };
				for (size_t j = clusterOffsets[i]; j < clusterOffsets[i + 1]; ++j)
				{
					const uint32_t v{ clusterIndices[j] };
					const uint32_t w{ input.vertexWeights != nullptr ? input.vertexWeights[v] : 1u };
					if (w == 0)
					{
						continue; // 重み 0 の頂点は共有に数えない(MeshletBuildOptions::groupSeamVertexWeight = 0)
					}
					for (size_t k = refOffsets[v]; k < refOffsets[v + 1]; ++k)
					{
						const uint32_t c{ refData[k] };
						if (c == static_cast<uint32_t>(i))
						{
							continue;
						}
						// slots[c] は他のクラスタの処理で古い値が残りうるので、範囲と中身の両方で確かめる。
						const uint32_t slot{ slots[c] };
						if (slot < adjacency.clusters.size() - begin && adjacency.clusters[begin + slot] == c)
						{
							++adjacency.shared[begin + slot];
							adjacency.weight[begin + slot] += w;
						}
						else
						{
							slots[c] = static_cast<uint32_t>(adjacency.clusters.size() - begin);
							adjacency.clusters.push_back(c);
							adjacency.shared.push_back(1);
							adjacency.weight.push_back(w);
						}
					}
				}
				// 共有の少ない隣接を落とす(並びは保つ)。
				size_t write{ begin };
				for (size_t a = begin; a < adjacency.clusters.size(); ++a)
				{
					if (adjacency.shared[a] < input.minSharedVertices)
					{
						continue;
					}
					adjacency.clusters[write] = adjacency.clusters[a];
					adjacency.shared[write] = adjacency.shared[a];
					adjacency.weight[write] = adjacency.weight[a];
					++write;
				}
				adjacency.clusters.resize(write);
				adjacency.shared.resize(write);
				adjacency.weight.resize(write);
				adjacency.offsets[i + 1] = static_cast<uint32_t>(write);
			}
		}

		struct ClusterGroup final
		{
			int32_t group;
			int32_t next;
			uint32_t size; // 根以外は 0
			uint32_t vertices;
			float center[3];
			float radius;
		};

		struct GroupOrder final
		{
			uint32_t id;
			int32_t order;
		};

		void HeapPush(GroupOrder* heap, size_t size, const GroupOrder item)
		{
			heap[size++] = item;
			size_t i{ size - 1 };
			while (i > 0 && heap[i].order < heap[(i - 1) / 2].order)
			{
				const size_t p{ (i - 1) / 2 };
				std::swap(heap[i], heap[p]);
				i = p;
			}
		}

		GroupOrder HeapPop(GroupOrder* heap, size_t size)
		{
			ZEN_ASSERT(size > 0);
			const GroupOrder top{ heap[0] };
			heap[0] = heap[--size];
			size_t i{ 0 };
			while (i * 2 + 1 < size)
			{
				size_t j{ i * 2 + 1 };
				j += (j + 1 < size && heap[j + 1].order < heap[j].order) ? 1 : 0;
				if (heap[j].order >= heap[i].order)
				{
					break;
				}
				std::swap(heap[i], heap[j]);
				i = j;
			}
			return top;
		}

		void MergeBounds(ClusterGroup& target, const ClusterGroup& source)
		{
			const float r1{ target.radius };
			const float r2{ source.radius };
			const float dx{ source.center[0] - target.center[0] };
			const float dy{ source.center[1] - target.center[1] };
			const float dz{ source.center[2] - target.center[2] };
			const float d{ std::sqrt(dx * dx + dy * dy + dz * dz) };
			if (d + r1 < r2)
			{
				target.center[0] = source.center[0];
				target.center[1] = source.center[1];
				target.center[2] = source.center[2];
				target.radius = source.radius;
				return;
			}
			if (d + r2 > r1)
			{
				const float k{ d > 0.0f ? (d + r2 - r1) / (2.0f * d) : 0.0f };
				target.center[0] += dx * k;
				target.center[1] += dy * k;
				target.center[2] += dz * k;
				target.radius = (d + r2 + r1) / 2.0f;
			}
		}

		float BoundsScore(const ClusterGroup& target, const ClusterGroup& source)
		{
			const float r1{ target.radius };
			const float r2{ source.radius };
			const float dx{ source.center[0] - target.center[0] };
			const float dy{ source.center[1] - target.center[1] };
			const float dz{ source.center[2] - target.center[2] };
			const float d{ std::sqrt(dx * dx + dy * dy + dz * dz) };
			const float mr{ d + r1 < r2 ? r2 : (d + r2 < r1 ? r1 : (d + r2 + r1) / 2.0f) };
			return mr > 0.0f ? r1 / mr : 0.0f;
		}

		// グループ id の相手を選ぶ(共有の重み × (1/√頂点数 の和)× 球の近さが最大)。sharedAcc / weightAcc は 0 で入り 0 で返す。
		int32_t PickGroupToMerge(const std::vector<ClusterGroup>& groups, const int32_t id, const ClusterAdjacency& adjacency,
			const size_t maxPartitionSize, const bool useBounds, std::vector<uint32_t>& sharedAcc, std::vector<uint32_t>& weightAcc,
			uint32_t& outShared)
		{
			ZEN_ASSERT(groups[id].size > 0);
			const float groupRsqrt{ 1.0f / std::sqrt(static_cast<float>(groups[id].vertices)) };
			int32_t bestGroup{ -1 };
			float bestScore{ 0.0f };
			uint32_t bestShared{ 0 };
			for (int32_t ci = id; ci >= 0; ci = groups[ci].next)
			{
				for (uint32_t adj = adjacency.offsets[ci]; adj != adjacency.offsets[ci + 1]; ++adj)
				{
					const int32_t other{ groups[adjacency.clusters[adj]].group };
					if (other >= 0)
					{
						sharedAcc[other] += adjacency.shared[adj];
						weightAcc[other] += adjacency.weight[adj];
					}
				}
			}
			for (int32_t ci = id; ci >= 0; ci = groups[ci].next)
			{
				for (uint32_t adj = adjacency.offsets[ci]; adj != adjacency.offsets[ci + 1]; ++adj)
				{
					const int32_t other{ groups[adjacency.clusters[adj]].group };
					if (other < 0 || sharedAcc[other] == 0)
					{
						continue;
					}
					// 次の呼び出しが 0 を見るよう、早期 return の前に必ず戻す。
					const uint32_t shared{ sharedAcc[other] };
					const uint32_t weight{ weightAcc[other] };
					sharedAcc[other] = 0;
					weightAcc[other] = 0;
					ZEN_ASSERT(groups[other].size > 0);
					if (groups[id].size + groups[other].size > maxPartitionSize)
					{
						continue;
					}
					const float otherRsqrt{ 1.0f / std::sqrt(static_cast<float>(groups[other].vertices)) };
					float score{ static_cast<float>(weight) * (groupRsqrt + otherRsqrt) };
					if (useBounds)
					{
						score *= 1.0f + 0.4f * BoundsScore(groups[id], groups[other]);
					}
					if (score > bestScore)
					{
						bestGroup = other;
						bestScore = score;
						bestShared = shared;
					}
				}
			}
			outShared = bestShared;
			return bestGroup;
		}

		// 小さいグループを近い(球の)グループへ併合する(隣接の無い余り物の処理)。
		void MergeLeaf(std::vector<ClusterGroup>& groups, const uint32_t* order, const size_t count,
			const size_t targetPartitionSize, const size_t maxPartitionSize)
		{
			for (size_t i = 0; i < count; ++i)
			{
				const uint32_t id{ order[i] };
				if (groups[id].size == 0 || groups[id].size >= targetPartitionSize)
				{
					continue;
				}
				float bestScore{ -1.0f };
				int32_t bestGroup{ -1 };
				for (size_t j = 0; j < count; ++j)
				{
					const uint32_t other{ order[j] };
					if (id == other || groups[other].size == 0 || groups[id].size + groups[other].size > maxPartitionSize)
					{
						continue;
					}
					const float score{ BoundsScore(groups[id], groups[other]) };
					if (score > bestScore)
					{
						bestScore = score;
						bestGroup = static_cast<int32_t>(other);
					}
				}
				// id を相手の方へ併合する(同じ相手へ何度も併合できて目標に届きやすい)。
				if (bestGroup != -1)
				{
					int32_t tail{ bestGroup };
					while (groups[tail].next >= 0)
					{
						tail = groups[tail].next;
					}
					groups[tail].next = static_cast<int32_t>(id);
					groups[bestGroup].size += groups[id].size;
					groups[id].size = 0;
					MergeBounds(groups[bestGroup], groups[id]);
					groups[id].radius = 0.0f;
				}
			}
		}

		size_t MergePartition(uint32_t* order, const size_t count, const std::vector<ClusterGroup>& groups, const int32_t axis, const float pivot)
		{
			size_t m{ 0 };
			for (size_t i = 0; i < count; ++i)
			{
				const float v{ groups[order[i]].center[axis] };
				std::swap(order[m], order[i]);
				m += v < pivot ? 1 : 0;
			}
			return m;
		}

		void MergeSpatial(std::vector<ClusterGroup>& groups, uint32_t* order, const size_t count, const size_t targetPartitionSize,
			const size_t maxPartitionSize, const size_t leafSize, const int32_t depth)
		{
			size_t total{ 0 };
			for (size_t i = 0; i < count; ++i)
			{
				total += groups[order[i]].size;
			}
			if (total <= maxPartitionSize || count <= leafSize)
			{
				MergeLeaf(groups, order, count, targetPartitionSize, maxPartitionSize);
				return;
			}
			float mean[3]{};
			float vars[3]{};
			float runc{ 1.0f };
			float runs{ 1.0f };
			for (size_t i = 0; i < count; ++i, runc += 1.0f, runs = 1.0f / runc)
			{
				const float* point{ groups[order[i]].center };
				for (int32_t k = 0; k < 3; ++k)
				{
					const float delta{ point[k] - mean[k] };
					mean[k] += delta * runs;
					vars[k] += delta * (point[k] - mean[k]);
				}
			}
			const int32_t axis{ (vars[0] >= vars[1] && vars[0] >= vars[2]) ? 0 : (vars[1] >= vars[2] ? 1 : 2) };
			size_t middle{ MergePartition(order, count, groups, axis, mean[axis]) };
			if (middle <= leafSize / 2 || count - middle <= leafSize / 2 || depth >= kMergeDepthCutoff)
			{
				middle = count / 2;
			}
			MergeSpatial(groups, order, middle, targetPartitionSize, maxPartitionSize, leafSize, depth + 1);
			MergeSpatial(groups, order + middle, count - middle, targetPartitionSize, maxPartitionSize, leafSize, depth + 1);
		}
		// @thirdparty End - meshoptimizer partition
	}

	size_t PartitionClustersWeighted(uint32_t* destination, const ClusterPartitionInput& input)
	{
		ZEN_ASSERT(input.targetPartitionSize > 0);
		ZEN_ASSERT(input.vertexPositions == nullptr || (input.vertexPositionsStride >= 12 && input.vertexPositionsStride % sizeof(float) == 0));
		if (input.clusterCount == 0)
		{
			return 0;
		}
		// @thirdparty Begin - meshoptimizer partition
		const size_t maxPartitionSize{ input.targetPartitionSize + input.targetPartitionSize / 3 };
		const size_t clusterCount{ input.clusterCount };
		const bool useBounds{ input.vertexPositions != nullptr };

		std::vector<uint32_t> clusterIndices;
		std::vector<uint32_t> clusterOffsets;
		FilterClusterIndices(clusterIndices, clusterOffsets, input);
		ClusterAdjacency adjacency{};
		BuildClusterAdjacency(adjacency, clusterIndices, clusterOffsets, input);

		std::vector<ClusterGroup> groups(clusterCount);
		std::vector<GroupOrder> order(clusterCount);
		size_t pending{ 0 };
		std::vector<uint32_t> sharedAcc(clusterCount, 0);
		std::vector<uint32_t> weightAcc(clusterCount, 0);
		for (size_t i = 0; i < clusterCount; ++i)
		{
			ClusterGroup& g{ groups[i] };
			g.group = static_cast<int32_t>(i);
			g.next = -1;
			g.size = 1;
			g.vertices = clusterOffsets[i + 1] - clusterOffsets[i];
			ZEN_ASSERT(g.vertices > 0);
			g.center[0] = g.center[1] = g.center[2] = 0.0f;
			g.radius = 0.0f;
			if (useBounds)
			{
				g.radius = ComputeClusterBounds(clusterIndices.data() + clusterOffsets[i], g.vertices, input.vertexPositions,
					input.vertexPositionsStride, g.center);
			}
			HeapPush(order.data(), pending++, GroupOrder{ static_cast<uint32_t>(i), static_cast<int32_t>(g.vertices) });
		}

		// 最小のグループから、最も良い相手と併合していく。
		while (pending != 0)
		{
			GroupOrder top{ HeapPop(order.data(), pending--) };
			if (groups[top.id].size == 0)
			{
				continue; // 既に別のグループへ併合された
			}
			// このグループのクラスタを一旦外す(相手に選ばれない)。ヒープへ戻すときに付け直す。
			for (int32_t i = static_cast<int32_t>(top.id); i >= 0; i = groups[i].next)
			{
				ZEN_ASSERT(groups[i].group == static_cast<int32_t>(top.id));
				groups[i].group = -1;
			}
			if (groups[top.id].size >= input.targetPartitionSize)
			{
				continue; // 十分大きい = このまま出す
			}
			uint32_t bestShared{ 0 };
			const int32_t bestGroup{ PickGroupToMerge(groups, static_cast<int32_t>(top.id), adjacency, maxPartitionSize, useBounds,
				sharedAcc, weightAcc, bestShared) };
			if (bestGroup == -1)
			{
				continue; // もう大きくできない = このまま出す
			}
			int32_t tail{ static_cast<int32_t>(top.id) };
			while (groups[tail].next >= 0)
			{
				tail = groups[tail].next;
			}
			groups[tail].next = bestGroup;
			groups[top.id].size += groups[bestGroup].size;
			// 頂点数は O(1) の近似(共有分を引く。本当の数を数え直さない)。
			groups[top.id].vertices += groups[bestGroup].vertices;
			groups[top.id].vertices = (groups[top.id].vertices > bestShared) ? groups[top.id].vertices - bestShared : 1;
			groups[bestGroup].size = 0;
			groups[bestGroup].vertices = 0;
			if (useBounds)
			{
				MergeBounds(groups[top.id], groups[bestGroup]);
				groups[bestGroup].radius = 0.0f;
			}
			for (int32_t i = static_cast<int32_t>(top.id); i >= 0; i = groups[i].next)
			{
				groups[i].group = static_cast<int32_t>(top.id);
			}
			top.order = static_cast<int32_t>(groups[top.id].vertices);
			HeapPush(order.data(), pending++, top);
		}

		// 位置があれば、小さいグループを空間の近さだけで併合する(spatialMerge = false で外す。MeshletCookQuality.md §96 の比較用)。
		if (useBounds && input.spatialMerge)
		{
			std::vector<uint32_t> mergeOrder;
			mergeOrder.reserve(clusterCount);
			for (size_t i = 0; i < clusterCount; ++i)
			{
				if (groups[i].size != 0)
				{
					mergeOrder.push_back(static_cast<uint32_t>(i));
				}
			}
			MergeSpatial(groups, mergeOrder.data(), mergeOrder.size(), input.targetPartitionSize, maxPartitionSize, /*leafSize*/ 8, 0);
		}

		size_t nextGroup{ 0 };
		for (size_t i = 0; i < clusterCount; ++i)
		{
			if (groups[i].size == 0)
			{
				continue;
			}
			for (int32_t j = static_cast<int32_t>(i); j >= 0; j = groups[j].next)
			{
				destination[j] = static_cast<uint32_t>(nextGroup);
			}
			++nextGroup;
		}
		ZEN_ASSERT(nextGroup <= clusterCount);
		return nextGroup;
		// @thirdparty End - meshoptimizer partition
	}

	size_t PartitionClustersGraphCut(uint32_t* destination, const ClusterPartitionInput& input, const size_t groupCount)
	{
		const size_t clusterCount{ input.clusterCount };
		if (clusterCount == 0)
		{
			return 0;
		}
		std::vector<uint32_t> clusterIndices;
		std::vector<uint32_t> clusterOffsets;
		FilterClusterIndices(clusterIndices, clusterOffsets, input);
		ClusterAdjacency adjacency;
		BuildClusterAdjacency(adjacency, clusterIndices, clusterOffsets, input);
		PartitionGraph graph{};
		graph.offsets = adjacency.offsets;
		graph.neighbors = adjacency.clusters;
		graph.edgeWeights = adjacency.weight;
		graph.nodeWeights.assign(clusterCount, 1u);
		if (input.vertexPositions != nullptr)
		{
			graph.centroids.resize(clusterCount * 3);
			for (size_t i = 0; i < clusterCount; ++i)
			{
				(void)ComputeClusterBounds(&clusterIndices[clusterOffsets[i]], clusterOffsets[i + 1] - clusterOffsets[i], input.vertexPositions,
					input.vertexPositionsStride, &graph.centroids[i * 3]);
			}
		}
		const size_t target{ std::max<size_t>(1, input.targetPartitionSize) };
		const size_t parts{ groupCount != 0 ? groupCount : (clusterCount + target - 1) / target };
		uint32_t actualCount{ 0 };
		// §100: METIS の k-way(GKM)か、再帰的な二分割(Own / Metis)。
		const std::vector<uint32_t> group{ (input.graphKway && input.graphBackend == GraphPartitionBackend::Metis)
			? PartitionGraphKway(graph, static_cast<uint32_t>(parts), static_cast<uint32_t>(target + target / 3), actualCount)
			: PartitionGraphRecursive(graph, static_cast<uint32_t>(parts), static_cast<uint32_t>(target + target / 3), actualCount, input.graphBackend) };
		std::copy(group.begin(), group.end(), destination);
		return actualCount;
	}

	size_t PartitionClustersGraphCut(uint32_t* destination, const ClusterPartitionInput& input)
	{
		return PartitionClustersGraphCut(destination, input, 0);
	}
}
