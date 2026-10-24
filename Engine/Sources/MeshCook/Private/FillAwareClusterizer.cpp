#include "FillAwareClusterizer.h"

#include <ZnCore/Misc/ThirdPartyWarnings.h>

ZEN_THIRD_PARTY_INCLUDES_START
#include <meshoptimizer.h>
ZEN_THIRD_PARTY_INCLUDES_END

#include <algorithm>
#include <cstddef>
#include <array>
#include <cfloat>
#include <cstring>
#include <limits>
#include <numeric>
#include <utility>

namespace zen
{
	namespace
	{
		struct TriangleBox final
		{
			float lo[3];
			float hi[3];
			float centroid[3];
		};

		// 箱の表面積の半分(SAH の重み。点 = 0)。
		[[nodiscard]] float HalfArea(const float lo[3], const float hi[3])
		{
			const float dx{ std::max(hi[0] - lo[0], 0.0f) };
			const float dy{ std::max(hi[1] - lo[1], 0.0f) };
			const float dz{ std::max(hi[2] - lo[2], 0.0f) };
			return dx * dy + dy * dz + dz * dx;
		}

		void Grow(float lo[3], float hi[3], const TriangleBox& box)
		{
			for (uint32_t k = 0; k < 3; ++k)
			{
				lo[k] = std::min(lo[k], box.lo[k]);
				hi[k] = std::max(hi[k], box.hi[k]);
			}
		}

		// 三角形 n 枚・一意頂点 v 個を入れるのに要るクラスタ数の見積もり。1 クラスタに入る三角形 = min(上限, floor(頂点の上限 × n / v))
		// (節の頂点の密度がクラスタでも同じと見る。三角形は分けられないので floor。面ごとに頂点を分けた入力 = 3 頂点 / 三角形なら 42 枚)。
		// ceil(n / 128) と ceil(v / 128) の大きい方以上(見積もりであって厳密な下限ではない)。
		[[nodiscard]] uint32_t ClusterEstimate(const uint32_t triangles, const uint32_t vertices, const FillAwareClusterSettings& s)
		{
			const uint64_t byVertices{ vertices > 0 ? static_cast<uint64_t>(s.maxVertices) * triangles / vertices : s.maxTriangles };
			const uint32_t capacity{ static_cast<uint32_t>(std::clamp<uint64_t>(byVertices, 1, s.maxTriangles)) };
			return (triangles + capacity - 1) / capacity;
		}

		// 貪欲な葉の詰め方の cone の重み(BuildMeshlets.cpp の kConeWeight と同じ)。
		constexpr float kGreedyConeWeight{ 0.25f };

		struct Node final
		{
			uint32_t begin;
			uint32_t end;
		};
	}

	FillAwareClusters BuildFillAwareClusters(const std::vector<uint32_t>& indices, const float* const positions, const size_t positionStride,
		const FillAwareClusterSettings& settings)
	{
		FillAwareClusters out{};
		const uint32_t triangleCount{ static_cast<uint32_t>(indices.size() / 3) };
		if (triangleCount == 0)
		{
			return out;
		}
		// 頂点を局所番号へ(index で数える = 継ぎ目の複製は別の頂点)。
		std::vector<uint32_t> uniqueVertices{ indices.begin(), indices.begin() + static_cast<ptrdiff_t>(triangleCount) * 3 };
		std::sort(uniqueVertices.begin(), uniqueVertices.end());
		uniqueVertices.erase(std::unique(uniqueVertices.begin(), uniqueVertices.end()), uniqueVertices.end());
		std::vector<uint32_t> corners(static_cast<size_t>(triangleCount) * 3);
		for (size_t i = 0; i < corners.size(); ++i)
		{
			corners[i] = static_cast<uint32_t>(std::lower_bound(uniqueVertices.begin(), uniqueVertices.end(), indices[i]) - uniqueVertices.begin());
		}
		std::vector<TriangleBox> boxes(triangleCount);
		for (uint32_t t = 0; t < triangleCount; ++t)
		{
			TriangleBox& box{ boxes[t] };
			for (uint32_t k = 0; k < 3; ++k)
			{
				box.lo[k] = FLT_MAX;
				box.hi[k] = -FLT_MAX;
			}
			for (uint32_t c = 0; c < 3; ++c)
			{
				const float* const p{ reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(positions)
					+ static_cast<size_t>(indices[static_cast<size_t>(t) * 3 + c]) * positionStride) };
				for (uint32_t k = 0; k < 3; ++k)
				{
					box.lo[k] = std::min(box.lo[k], p[k]);
					box.hi[k] = std::max(box.hi[k], p[k]);
				}
			}
			for (uint32_t k = 0; k < 3; ++k)
			{
				box.centroid[k] = 0.5f * (box.lo[k] + box.hi[k]);
			}
		}

		std::vector<uint32_t> order(triangleCount);
		std::iota(order.begin(), order.end(), 0u);
		std::vector<uint32_t> stamp(uniqueVertices.size(), 0);
		uint32_t token{ 0 };
		const auto nextToken = [&]
		{
			if (++token == 0) // 一周したら印を消す(実際には届かない)
			{
				std::fill(stamp.begin(), stamp.end(), 0u);
				token = 1;
			}
			return token;
		};
		// 範囲の一意頂点数。
		const auto countVertices = [&](const uint32_t* first, const uint32_t count)
		{
			const uint32_t mark{ nextToken() };
			uint32_t vertices{ 0 };
			for (uint32_t i = 0; i < count; ++i)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					const uint32_t v{ corners[static_cast<size_t>(first[i]) * 3 + c] };
					if (stamp[v] != mark)
					{
						stamp[v] = mark;
						++vertices;
					}
				}
			}
			return vertices;
		};

		std::array<std::vector<uint32_t>, 3> sorted{};
		std::vector<float> prefixArea{}, suffixArea{};
		std::vector<uint32_t> prefixVertices{}, suffixVertices{};
		std::vector<uint32_t> localOf(uniqueVertices.size(), 0);
		std::vector<Node> stack{ Node{ 0, triangleCount } };
		while (!stack.empty())
		{
			const Node node{ stack.back() };
			stack.pop_back();
			const uint32_t count{ node.end - node.begin };
			const uint32_t vertices{ countVertices(&order[node.begin], count) };
			if (count <= settings.maxTriangles && vertices <= settings.maxVertices)
			{
				// 葉: 頂点は現れた順に局所番号を振る。
				FillAwareCluster cluster{};
				cluster.vertexOffset = static_cast<uint32_t>(out.vertices.size());
				cluster.triangleOffset = static_cast<uint32_t>(out.triangles.size());
				cluster.triangleCount = count;
				const uint32_t mark{ nextToken() };
				for (uint32_t i = node.begin; i < node.end; ++i)
				{
					for (uint32_t c = 0; c < 3; ++c)
					{
						const uint32_t v{ corners[static_cast<size_t>(order[i]) * 3 + c] };
						if (stamp[v] != mark)
						{
							stamp[v] = mark;
							localOf[v] = cluster.vertexCount++;
							out.vertices.push_back(uniqueVertices[v]);
						}
						out.triangles.push_back(static_cast<uint8_t>(localOf[v]));
					}
				}
				out.clusters.push_back(cluster);
				continue;
			}

			const uint32_t parentClusters{ ClusterEstimate(count, vertices, settings) };
			if (parentClusters <= settings.greedyLeafClusters)
			{
				// 節の三角形を局所の頂点番号に詰め直し(meshopt の作業配列は頂点数に比例するので、メッシュ全体の頂点数で呼ばない)、貪欲に詰める。
				const uint32_t mark{ nextToken() };
				std::vector<uint32_t> nodeVertices{};
				std::vector<uint32_t> nodeIndices{};
				nodeIndices.reserve(static_cast<size_t>(count) * 3);
				for (uint32_t i = node.begin; i < node.end; ++i)
				{
					for (uint32_t c = 0; c < 3; ++c)
					{
						const uint32_t v{ corners[static_cast<size_t>(order[i]) * 3 + c] };
						if (stamp[v] != mark)
						{
							stamp[v] = mark;
							localOf[v] = static_cast<uint32_t>(nodeVertices.size());
							nodeVertices.push_back(v);
						}
						nodeIndices.push_back(localOf[v]);
					}
				}
				std::vector<float> nodePositions(nodeVertices.size() * 3);
				for (size_t v = 0; v < nodeVertices.size(); ++v)
				{
					const float* const p{ reinterpret_cast<const float*>(reinterpret_cast<const unsigned char*>(positions)
						+ static_cast<size_t>(uniqueVertices[nodeVertices[v]]) * positionStride) };
					nodePositions[v * 3 + 0] = p[0];
					nodePositions[v * 3 + 1] = p[1];
					nodePositions[v * 3 + 2] = p[2];
				}
				const size_t maxMeshlets{ meshopt_buildMeshletsBound(nodeIndices.size(), settings.maxVertices, settings.maxTriangles) };
				std::vector<meshopt_Meshlet> meshlets(maxMeshlets);
				std::vector<uint32_t> meshletVertices(maxMeshlets * settings.maxVertices);
				std::vector<unsigned char> meshletTriangles(maxMeshlets * settings.maxTriangles * 3);
				const size_t built{ meshopt_buildMeshlets(meshlets.data(), meshletVertices.data(), meshletTriangles.data(),
					nodeIndices.data(), nodeIndices.size(), nodePositions.data(), nodeVertices.size(), sizeof(float) * 3,
					settings.maxVertices, settings.maxTriangles, kGreedyConeWeight) };
				for (size_t m = 0; m < built; ++m)
				{
					const meshopt_Meshlet& local{ meshlets[m] };
					FillAwareCluster cluster{};
					cluster.vertexOffset = static_cast<uint32_t>(out.vertices.size());
					cluster.triangleOffset = static_cast<uint32_t>(out.triangles.size());
					cluster.vertexCount = local.vertex_count;
					cluster.triangleCount = local.triangle_count;
					for (uint32_t v = 0; v < local.vertex_count; ++v)
					{
						out.vertices.push_back(uniqueVertices[nodeVertices[meshletVertices[local.vertex_offset + v]]]);
					}
					out.triangles.insert(out.triangles.end(), meshletTriangles.begin() + local.triangle_offset,
						meshletTriangles.begin() + local.triangle_offset + static_cast<size_t>(local.triangle_count) * 3);
					out.clusters.push_back(cluster);
				}
				continue;
			}
			float parentLo[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
			float parentHi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
			for (uint32_t i = node.begin; i < node.end; ++i)
			{
				Grow(parentLo, parentHi, boxes[order[i]]);
			}
			const float parentArea{ HalfArea(parentLo, parentHi) };
			prefixArea.resize(count + 1);
			suffixArea.resize(count + 1);
			prefixVertices.resize(count + 1);
			suffixVertices.resize(count + 1);
			float bestCost{ std::numeric_limits<float>::infinity() };
			uint32_t bestAxis{ 0 };
			uint32_t bestSplit{ count / 2 };
			for (uint32_t axis = 0; axis < 3; ++axis)
			{
				std::vector<uint32_t>& list{ sorted[axis] };
				list.assign(order.begin() + node.begin, order.begin() + node.end);
				std::sort(list.begin(), list.end(), [&](const uint32_t a, const uint32_t b)
				{
					const float ca{ boxes[a].centroid[axis] };
					const float cb{ boxes[b].centroid[axis] };
					return ca < cb || (ca == cb && a < b);
				});
				// 前から: 先頭 i 枚の箱と一意頂点。
				{
					float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
					float hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					const uint32_t mark{ nextToken() };
					uint32_t seen{ 0 };
					prefixArea[0] = 0.0f;
					prefixVertices[0] = 0;
					for (uint32_t i = 0; i < count; ++i)
					{
						Grow(lo, hi, boxes[list[i]]);
						for (uint32_t c = 0; c < 3; ++c)
						{
							const uint32_t v{ corners[static_cast<size_t>(list[i]) * 3 + c] };
							seen += stamp[v] != mark ? 1u : 0u;
							stamp[v] = mark;
						}
						prefixArea[i + 1] = HalfArea(lo, hi);
						prefixVertices[i + 1] = seen;
					}
				}
				// 後ろから: i 枚目以降の箱と一意頂点。
				{
					float lo[3]{ FLT_MAX, FLT_MAX, FLT_MAX };
					float hi[3]{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
					const uint32_t mark{ nextToken() };
					uint32_t seen{ 0 };
					suffixArea[count] = 0.0f;
					suffixVertices[count] = 0;
					for (uint32_t i = count; i-- > 0;)
					{
						Grow(lo, hi, boxes[list[i]]);
						for (uint32_t c = 0; c < 3; ++c)
						{
							const uint32_t v{ corners[static_cast<size_t>(list[i]) * 3 + c] };
							seen += stamp[v] != mark ? 1u : 0u;
							stamp[v] = mark;
						}
						suffixArea[i] = HalfArea(lo, hi);
						suffixVertices[i] = seen;
					}
				}
				const float sahScale{ parentArea > 0.0f ? 1.0f / (parentArea * static_cast<float>(count)) : 0.0f };
				for (uint32_t i = 1; i < count; ++i)
				{
					const uint32_t leftTriangles{ i };
					const uint32_t rightTriangles{ count - i };
					const uint32_t leftVertices{ prefixVertices[i] };
					const uint32_t rightVertices{ suffixVertices[i] };
					// 見積もりは厳密な下限ではない(頂点の密度は左右で違う)ので、子の和が親を下回る分は 0 とする。
					const int64_t extra{ std::max<int64_t>(0, static_cast<int64_t>(ClusterEstimate(leftTriangles, leftVertices, settings))
						+ static_cast<int64_t>(ClusterEstimate(rightTriangles, rightVertices, settings)) - static_cast<int64_t>(parentClusters)) };
					const float sah{ (prefixArea[i] * static_cast<float>(leftTriangles) + suffixArea[i] * static_cast<float>(rightTriangles)) * sahScale };
					const uint32_t cutVertices{ leftVertices + rightVertices - vertices };
					const float cut{ static_cast<float>(cutVertices) / static_cast<float>(std::min(leftVertices, rightVertices)) };
					const float cost{ sah + settings.fillWeight * static_cast<float>(extra) + settings.connectivityWeight * cut };
					// 同じ費用なら中央に近い切れ目(退化した入力 = SAH も増分も 0 で片側を 1 枚ずつ削り続けて O(n²) になるのを避ける)。
					const uint32_t offCenter{ i > count / 2 ? i - count / 2 : count / 2 - i };
					const uint32_t bestOffCenter{ bestSplit > count / 2 ? bestSplit - count / 2 : count / 2 - bestSplit };
					if (cost < bestCost || (cost == bestCost && offCenter < bestOffCenter))
					{
						bestCost = cost;
						bestAxis = axis;
						bestSplit = i;
					}
				}
			}
			std::copy(sorted[bestAxis].begin(), sorted[bestAxis].end(), order.begin() + node.begin);
			// 左を先に処理する(深さ優先の順 = 出力のクラスタが空間的に並ぶ)。
			stack.push_back(Node{ node.begin + bestSplit, node.end });
			stack.push_back(Node{ node.begin, node.begin + bestSplit });
		}
		return out;
	}
}
