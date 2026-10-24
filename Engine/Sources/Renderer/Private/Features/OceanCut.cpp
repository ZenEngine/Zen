#include <ZnRenderer/OceanCut.h>
#include <algorithm>
#include <cmath>
#include <queue>
#include <unordered_map>

namespace zen
{
	namespace
	{
		[[nodiscard]] int32_t FloorDiv(const float value, const float size) noexcept
		{
			return static_cast<int32_t>(std::floor(value / size));
		}

		/** ノード AABB(y = 海面 ± heightBound)と点の距離。 */
		[[nodiscard]] float DistanceToNode(const OceanCutParams& params, const OceanNodeKey& key, const Vector3f& p) noexcept
		{
			const float size{ OceanNodeSize(params, key.lod) };
			const float minX{ static_cast<float>(key.gridX) * size };
			const float minZ{ static_cast<float>(key.gridZ) * size };
			const float dx{ (std::max)({ minX - p.GetX(), 0.0f, p.GetX() - (minX + size) }) };
			const float dy{ (std::max)({ params.oceanY - params.heightBound - p.GetY(), 0.0f, p.GetY() - (params.oceanY + params.heightBound) }) };
			const float dz{ (std::max)({ minZ - p.GetZ(), 0.0f, p.GetZ() - (minZ + size) }) };
			return std::sqrt(dx * dx + dy * dy + dz * dz);
		}

		[[nodiscard]] bool KeyLess(const OceanNodeKey& a, const OceanNodeKey& b) noexcept
		{
			return a.Packed() < b.Packed();
		}

		/** 算術シフト(負の格子座標でも floor 相当)。 */
		[[nodiscard]] int32_t ShiftFloor(const int32_t v, const uint32_t bits) noexcept
		{
			return static_cast<int32_t>(std::floor(static_cast<double>(v) / static_cast<double>(1u << bits)));
		}
	}

	void ComputeOceanCut(const OceanCutParams& params, const Vector3f& cameraPos, std::vector<OceanNodeKey>& outCut)
	{
		outCut.clear();
		if (params.lodCount == 0 || params.lod0SizeMeters <= 0.0f || params.maxNodes == 0)
		{
			return;
		}
		const uint32_t rootLod{ params.lodCount - 1 };
		const float rootSize{ OceanNodeSize(params, rootLod) };
		const int32_t cx{ FloorDiv(cameraPos.GetX(), rootSize) };
		const int32_t cz{ FloorDiv(cameraPos.GetZ(), rootSize) };

		// **restricted quadtree**: 「分割の前提条件 = 4 隣接のカバーが自分と同 LOD 以下」を分割の**前**に
		// 再帰的に満たす(足りない隣を先に割り、予算込みで数える)。こうすると分割列のどこで予算が
		// 尽きても cut 全体で隣接 LOD 差 ≤1 が**不変条件**として成立する。
		// 旧実装(距離分割 → 事後修復)は予算飽和時に修復が置き去りになり、実測で 97% のカメラ位置に
		// ΔLOD≥2 の吸着不能な辺が残った(2026-09-01)。
		// 不変条件その 2: ノードは「分割」か「残留」のみ(捨てない = 被覆に穴を作らない)。
		std::unordered_map<uint64_t, OceanNodeKey> leaves{};
		leaves.reserve(params.maxNodes * 2);
		uint32_t nodeCount{ 9 };

		struct QueueEntry final
		{
			float ratio; // distance / size(小さいほど分割が必要)
			OceanNodeKey key;
			[[nodiscard]] bool operator<(const QueueEntry& other) const noexcept { return ratio > other.ratio; } // min-heap
		};
		const auto makeEntry{ [&](const OceanNodeKey& key) {
			const float size{ OceanNodeSize(params, key.lod) };
			return QueueEntry{ DistanceToNode(params, key, cameraPos) / size, key };
		} };
		std::priority_queue<QueueEntry> queue{};
		for (int32_t dz = -1; dz <= 1; ++dz)
		{
			for (int32_t dx = -1; dx <= 1; ++dx)
			{
				const OceanNodeKey root{ rootLod, cx + dx, cz + dz };
				leaves.emplace(root.Packed(), root);
				queue.push(makeEntry(root));
			}
		}

		/** (lod, gx, gz) のセルを覆う leaf(lod 以上へ遡って検索)。3×3 の外は nullptr。 */
		const auto findCovering{ [&](const uint32_t lod, const int32_t gx, const int32_t gz) -> const OceanNodeKey* {
			for (uint32_t l = lod; l < params.lodCount; ++l)
			{
				const auto it{ leaves.find(OceanNodeKey{ l, ShiftFloor(gx, l - lod), ShiftFloor(gz, l - lod) }.Packed()) };
				if (it != leaves.end())
				{
					return &it->second;
				}
			}
			return nullptr;
		} };

		/** key(leaf であること)を分割する。前提の隣接分割も再帰的に行う。失敗 = 予算切れのみ。 */
		const auto split{ [&](const auto& self, const OceanNodeKey& key) -> bool {
			if (key.lod == 0)
			{
				return false;
			}
			// 前提条件: 4 隣接セルのカバーが key.lod 以下(不変条件より高々 key.lod+1 なので再帰は 1 段ずつ)。
			const int32_t neighbours[4][2]{ { -1, 0 }, { 1, 0 }, { 0, -1 }, { 0, 1 } };
			for (const auto& d : neighbours)
			{
				const OceanNodeKey* cover{ findCovering(key.lod, key.gridX + d[0], key.gridZ + d[1]) };
				if (cover != nullptr && cover->lod > key.lod)
				{
					const OceanNodeKey coverKey{ *cover }; // self() が leaves を書き換えるためコピー
					if (!self(self, coverKey))
					{
						return false;
					}
				}
			}
			if (nodeCount + 3 > params.maxNodes)
			{
				return false;
			}
			leaves.erase(key.Packed());
			nodeCount += 3;
			for (int32_t dz = 0; dz < 2; ++dz)
			{
				for (int32_t dx = 0; dx < 2; ++dx)
				{
					const OceanNodeKey child{ key.lod - 1, key.gridX * 2 + dx, key.gridZ * 2 + dz };
					leaves.emplace(child.Packed(), child);
					queue.push(makeEntry(child)); // 子も距離駆動の分割候補になる(前提分割で生まれた子も同様)
				}
			}
			return true;
		} };

		// 距離駆動: ratio 昇順 = カメラ直下から確実に LOD0 へ届き、予算切れは最も要らない分割に集中する。
		while (!queue.empty())
		{
			const QueueEntry entry{ queue.top() };
			queue.pop();
			if (entry.ratio >= params.lodDistanceScale)
			{
				break; // 以降は全て分割不要(昇順)
			}
			if (nodeCount + 3 > params.maxNodes)
			{
				break; // どの分割も最低 +3 = 以降は全て失敗する
			}
			if (entry.key.lod == 0 || leaves.find(entry.key.Packed()) == leaves.end())
			{
				continue; // 前提分割で既に消えた leaf
			}
			(void)split(split, entry.key);
		}

		outCut.reserve(leaves.size());
		for (const auto& [packed, key] : leaves)
		{
			outCut.push_back(key);
		}
		std::sort(outCut.begin(), outCut.end(), KeyLess);
	}

	uint32_t ComputeOceanEdgeLodDelta(const OceanCutParams& params, const std::vector<OceanNodeKey>& cut, const OceanNodeKey& node)
	{
		if (node.lod + 1 >= params.lodCount)
		{
			return 0;
		}
		const auto coveredByCoarser{ [&](const int32_t gx, const int32_t gz) -> bool {
			const OceanNodeKey parent{ node.lod + 1, ShiftFloor(gx, 1), ShiftFloor(gz, 1) };
			return std::binary_search(cut.begin(), cut.end(), parent, KeyLess);
		} };
		uint32_t delta{ 0 };
		if (coveredByCoarser(node.gridX - 1, node.gridZ)) delta |= 1u << 0;
		if (coveredByCoarser(node.gridX + 1, node.gridZ)) delta |= 1u << 4;
		if (coveredByCoarser(node.gridX, node.gridZ - 1)) delta |= 1u << 8;
		if (coveredByCoarser(node.gridX, node.gridZ + 1)) delta |= 1u << 12;
		return delta;
	}

	uint32_t ComputeOceanCornerLodDelta(const OceanCutParams& params, const std::vector<OceanNodeKey>& cut, const OceanNodeKey& node)
	{
		/** 同 LOD 格子のセル (gx, gz) を覆う粗いノードとの差(2 段 → 1 段の順。自分以下の細かさなら 0)。 */
		const auto coarserCover{ [&](const int32_t gx, const int32_t gz) -> uint32_t {
			for (const uint32_t up : { 2u, 1u })
			{
				if (node.lod + up >= params.lodCount)
				{
					continue;
				}
				const OceanNodeKey cover{ node.lod + up, ShiftFloor(gx, up), ShiftFloor(gz, up) };
				if (std::binary_search(cut.begin(), cut.end(), cover, KeyLess))
				{
					return up;
				}
			}
			return 0;
		} };
		uint32_t result{ 0 };
		for (uint32_t corner = 0; corner < 4; ++corner)
		{
			const int32_t dx{ (corner & 1u) != 0 ? 1 : -1 };
			const int32_t dz{ (corner & 2u) != 0 ? 1 : -1 };
			const uint32_t delta{ (std::max)({ coarserCover(node.gridX + dx, node.gridZ), coarserCover(node.gridX, node.gridZ + dz),
				coarserCover(node.gridX + dx, node.gridZ + dz) }) };
			result |= delta << (corner * 4u);
		}
		return result;
	}
}
