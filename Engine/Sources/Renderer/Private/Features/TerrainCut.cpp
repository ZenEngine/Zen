#include <ZnRenderer/TerrainCut.h>
#include <algorithm>
#include <cmath>
#include <functional>
#include <queue>
#include <unordered_set>
#include <utility>

namespace zen
{
	uint32_t TerrainCutGrid::NodeAt(const uint32_t lod, const int32_t gx, const int32_t gz) const noexcept
	{
		if (lod >= lodCount || lod >= 16 || gx < 0 || gz < 0
			|| static_cast<uint32_t>(gx) >= GridWidth(lod) || static_cast<uint32_t>(gz) >= GridHeight(lod))
		{
			return kTerrainCutInvalidNode;
		}
		const std::vector<uint32_t>& table{ indexByLod[lod] };
		const size_t at{ static_cast<size_t>(gz) * GridWidth(lod) + static_cast<size_t>(gx) };
		return at < table.size() ? table[at] : kTerrainCutInvalidNode;
	}

	uint32_t TerrainCutGrid::ChildIndex(const TerrainCutParams& params, const uint32_t nodeIndex, const uint32_t dx, const uint32_t dz) const noexcept
	{
		if (nodeIndex >= params.nodes.size() || params.nodes[nodeIndex].lod == 0)
		{
			return kTerrainCutInvalidNode;
		}
		const TerrainCutNode& node{ params.nodes[nodeIndex] };
		return NodeAt(node.lod - 1, node.gridX * 2 + static_cast<int32_t>(dx), node.gridZ * 2 + static_cast<int32_t>(dz));
	}

	void BuildTerrainCutGrid(const TerrainCutParams& params, TerrainCutGrid& outGrid)
	{
		outGrid = TerrainCutGrid{};
		outGrid.lodCount = (std::min)(params.lodCount, 16u);
		outGrid.sectorsX = params.sectorsX;
		outGrid.sectorsZ = params.sectorsZ;
		for (uint32_t lod = 0; lod < outGrid.lodCount; ++lod)
		{
			outGrid.indexByLod[lod].assign(static_cast<size_t>(outGrid.GridWidth(lod)) * outGrid.GridHeight(lod), kTerrainCutInvalidNode);
		}
		for (uint32_t i = 0; i < params.nodes.size(); ++i)
		{
			const TerrainCutNode& node{ params.nodes[i] };
			if (node.lod >= outGrid.lodCount || node.gridX < 0 || node.gridZ < 0
				|| static_cast<uint32_t>(node.gridX) >= outGrid.GridWidth(node.lod)
				|| static_cast<uint32_t>(node.gridZ) >= outGrid.GridHeight(node.lod))
			{
				continue;
			}
			outGrid.indexByLod[node.lod][static_cast<size_t>(node.gridZ) * outGrid.GridWidth(node.lod) + static_cast<size_t>(node.gridX)] = i;
		}
	}

	namespace
	{
		struct NodeBox final
		{
			float minX, minY, minZ, maxX, maxY, maxZ;
		};

		NodeBox BoxOf(const TerrainCutParams& params, const TerrainCutNode& node)
		{
			const float size{ TerrainCutNodeSize(params, node.lod) };
			NodeBox box{};
			box.minX = params.origin.GetX() + static_cast<float>(node.gridX) * size;
			box.minZ = params.origin.GetZ() + static_cast<float>(node.gridZ) * size;
			box.maxX = box.minX + size;
			box.maxZ = box.minZ + size;
			box.minY = params.origin.GetY() + node.minHeight;
			box.maxY = params.origin.GetY() + node.maxHeight;
			return box;
		}
	}

	float TerrainCutNodeDistance(const TerrainCutParams& params, const TerrainCutNode& node, const Vector3f& p)
	{
		const NodeBox box{ BoxOf(params, node) };
		const float dx{ (std::max)({ box.minX - p.GetX(), 0.0f, p.GetX() - box.maxX }) };
		const float dy{ (std::max)({ box.minY - p.GetY(), 0.0f, p.GetY() - box.maxY }) };
		const float dz{ (std::max)({ box.minZ - p.GetZ(), 0.0f, p.GetZ() - box.maxZ }) };
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}

	float TerrainCutNodeFarDistance(const TerrainCutParams& params, const TerrainCutNode& node, const Vector3f& p)
	{
		const NodeBox box{ BoxOf(params, node) };
		const float dx{ (std::max)(std::fabs(p.GetX() - box.minX), std::fabs(p.GetX() - box.maxX)) };
		const float dy{ (std::max)(std::fabs(p.GetY() - box.minY), std::fabs(p.GetY() - box.maxY)) };
		const float dz{ (std::max)(std::fabs(p.GetZ() - box.minZ), std::fabs(p.GetZ() - box.maxZ)) };
		return std::sqrt(dx * dx + dy * dy + dz * dz);
	}

	namespace
	{
		uint32_t CollectChildren(const TerrainCutParams& params, const TerrainCutGrid& grid, const uint32_t index, uint32_t (&children)[4])
		{
			uint32_t count{ 0 };
			if (params.nodes[index].lod == 0)
			{
				return 0;
			}
			for (uint32_t dz = 0; dz < 2; ++dz)
			{
				for (uint32_t dx = 0; dx < 2; ++dx)
				{
					const uint32_t child{ grid.ChildIndex(params, index, dx, dz) };
					if (child != kTerrainCutInvalidNode && params.nodes[child].resident)
					{
						children[count++] = child;
					}
				}
			}
			return count;
		}

		/** 直前の cut でこのノードが分割されていたか(= 自分も祖先も cut に無い。cut は完全被覆なので子孫が居た)。 */
		bool WasSplitBefore(const TerrainCutParams& params, const TerrainCutGrid& grid, const std::vector<uint32_t>& previousCut, const uint32_t index)
		{
			if (previousCut.empty())
			{
				return false;
			}
			if (std::binary_search(previousCut.begin(), previousCut.end(), index))
			{
				return false;
			}
			const TerrainCutNode& node{ params.nodes[index] };
			int32_t gx{ node.gridX };
			int32_t gz{ node.gridZ };
			for (uint32_t lod = node.lod + 1; lod < grid.lodCount; ++lod)
			{
				gx >>= 1;
				gz >>= 1;
				const uint32_t ancestor{ grid.NodeAt(lod, gx, gz) };
				if (ancestor == kTerrainCutInvalidNode)
				{
					return false;
				}
				if (std::binary_search(previousCut.begin(), previousCut.end(), ancestor))
				{
					return false;
				}
			}
			return true;
		}
	}

	void ComputeTerrainCut(const TerrainCutParams& params, const TerrainCutGrid& grid, const Vector3f& cameraLocal,
		const std::vector<uint32_t>& previousCut, std::vector<uint32_t>& outCut)
	{
		const Span<const TerrainCutNode> nodes{ params.nodes };
		outCut.clear();
		const float hysteresis{ (std::max)(params.mergeHysteresis, 1.0f) };

		// 1) 距離ベースの再帰分割(近いノードから優先。子が揃っているノードだけ分割)。
		//    予算 = cut に入るノード数の上限。分割は「親 1 個 → 子 childCount 個」なので差分 childCount-1 を
		//    課金し、葉には課金しない。予算不足は「分割しない」だけで、ノードを捨てることはない。
		using Candidate = std::pair<float, uint32_t>; // (距離, node index)。近い順
		std::priority_queue<Candidate, std::vector<Candidate>, std::greater<Candidate>> queue{};
		for (uint32_t i = 0; i < params.rootCount && i < nodes.size(); ++i)
		{
			queue.emplace(TerrainCutNodeDistance(params, nodes[i], cameraLocal), i);
		}
		uint32_t budget{ params.maxNodes > queue.size() ? params.maxNodes - static_cast<uint32_t>(queue.size()) : 0u };
		while (!queue.empty())
		{
			const auto [distance, index]{ queue.top() };
			queue.pop();
			const TerrainCutNode& node{ nodes[index] };
			const float size{ TerrainCutNodeSize(params, node.lod) };
			uint32_t children[4]{};
			const uint32_t childCount{ CollectChildren(params, grid, index, children) };
			float threshold{ size * params.lodDistanceScale };
			if (WasSplitBefore(params, grid, previousCut, index))
			{
				threshold *= hysteresis;
			}
			const bool wantSplit{ node.lod > 0 && distance < threshold };
			if (wantSplit && childCount > 0 && budget + 1 >= childCount)
			{
				budget -= childCount - 1;
				for (uint32_t c = 0; c < childCount; ++c)
				{
					queue.emplace(TerrainCutNodeDistance(params, nodes[children[c]], cameraLocal), children[c]);
				}
			}
			else
			{
				outCut.push_back(index);
			}
		}

		// 2) 隣接 LOD 差 ≤1 の強制: 隣(同 LOD 格子の 4 方向)を覆う cut ノードが 2 段以上粗ければ、その粗い
		//    ノードを分割する(収束まで反復。上限回数で打ち切り)。
		for (int iteration = 0; iteration < 8; ++iteration)
		{
			std::unordered_set<uint32_t> cutSet(outCut.begin(), outCut.end());
			const auto findCovering{ [&](uint32_t lod, int32_t gx, int32_t gz) -> uint32_t {
				for (uint32_t l = lod; l < grid.lodCount; ++l)
				{
					const uint32_t idx{ grid.NodeAt(l, gx >> (l - lod), gz >> (l - lod)) };
					if (idx == kTerrainCutInvalidNode)
					{
						return kTerrainCutInvalidNode; // 格子外
					}
					if (cutSet.count(idx) != 0)
					{
						return idx;
					}
				}
				return kTerrainCutInvalidNode;
			} };
			std::vector<uint32_t> toSplit{};
			for (const uint32_t index : outCut)
			{
				const TerrainCutNode& node{ nodes[index] };
				const int32_t neighbours[4][2]{ { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
				for (const auto& d : neighbours)
				{
					const uint32_t cover{ findCovering(node.lod, node.gridX + d[0], node.gridZ + d[1]) };
					if (cover != kTerrainCutInvalidNode && nodes[cover].lod > node.lod + 1)
					{
						toSplit.push_back(cover);
					}
				}
			}
			if (toSplit.empty())
			{
				break;
			}
			std::sort(toSplit.begin(), toSplit.end());
			toSplit.erase(std::unique(toSplit.begin(), toSplit.end()), toSplit.end());
			bool changed{ false };
			for (const uint32_t index : toSplit)
			{
				uint32_t children[4]{};
				const uint32_t childCount{ CollectChildren(params, grid, index, children) };
				if (childCount == 0 || outCut.size() + childCount - 1 > params.maxNodes)
				{
					continue; // 分割不能(予算)。この辺は隣接差 2 のまま=微小な亀裂を許容
				}
				outCut.erase(std::remove(outCut.begin(), outCut.end(), index), outCut.end());
				for (uint32_t c = 0; c < childCount; ++c)
				{
					outCut.push_back(children[c]);
				}
				changed = true;
			}
			if (!changed)
			{
				break;
			}
		}
		std::sort(outCut.begin(), outCut.end());
	}

	uint32_t ComputeTerrainEdgeLodDelta(const TerrainCutParams& params, const TerrainCutGrid& grid,
		const std::vector<uint32_t>& cut, const uint32_t nodeIndex)
	{
		const TerrainCutNode& node{ params.nodes[nodeIndex] };
		const auto coveredByCoarser{ [&](int32_t gx, int32_t gz) -> bool {
			if (node.lod + 1 >= grid.lodCount)
			{
				return false;
			}
			const uint32_t parent{ grid.NodeAt(node.lod + 1, gx >> 1, gz >> 1) };
			return parent != kTerrainCutInvalidNode && std::binary_search(cut.begin(), cut.end(), parent);
		} };
		uint32_t delta{ 0 };
		if (coveredByCoarser(node.gridX - 1, node.gridZ)) delta |= 1u << 0;  // -X
		if (coveredByCoarser(node.gridX + 1, node.gridZ)) delta |= 1u << 4;  // +X
		if (coveredByCoarser(node.gridX, node.gridZ - 1)) delta |= 1u << 8;  // -Z
		if (coveredByCoarser(node.gridX, node.gridZ + 1)) delta |= 1u << 12; // +Z
		return delta;
	}
}
