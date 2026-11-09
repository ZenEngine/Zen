#include <ZnMeshCook/GraphPartition.h>

#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Misc/ThirdPartyWarnings.h>
#if ZEN_WITH_METIS
// §100: METIS 5.2(Engine/Thirdparty/metis。Apache 2.0)。include/metis.h は IDXTYPEWIDTH / REALTYPEWIDTH = 32 を定義済み。
ZEN_THIRD_PARTY_INCLUDES_START
#include <metis.h>
ZEN_THIRD_PARTY_INCLUDES_END
#endif

#include <algorithm>
#include <array>
#include <cfloat>
#include <cmath>
#include <cstring>
#include <deque>
#include <limits>
#include <numeric>
#include <set>
#include <utility>

namespace zen
{
	namespace
	{
		constexpr uint32_t kNone{ 0xFFFFFFFFu };
		// 粗くするのをやめる節の数(これ以下の粗いグラフを領域の成長で分ける)。
		constexpr uint32_t kCoarsenTo{ 64 };
		// 縮めても節がこの割合より減らなくなったら粗くするのをやめる(縮められる対が尽きた)。
		constexpr double kMinCoarsenRatio{ 0.95 };
		// 境界の移動の回数の上限(1 回 = 全部の境界の節を見直す)。改善が無くなれば先に止める。
		constexpr uint32_t kRefinePasses{ 8 };
		// 移動の候補を各側の利得の上位から何個まで見るか(範囲を外れる候補を飛ばす分)。
		constexpr uint32_t kRefineCandidateScan{ 8 };

		using GainKey = std::pair<int64_t, uint32_t>; // (−利得, 節): set の先頭 = 利得が最大で番号の小さい節

		[[nodiscard]] uint64_t TotalWeight(const PartitionGraph& graph)
		{
			uint64_t total{ 0 };
			for (const uint32_t w : graph.nodeWeights)
			{
				total += w;
			}
			return total;
		}

		// 左の重みが範囲 [lo, hi] からどれだけ外れているか(範囲内 = 0)。
		[[nodiscard]] uint64_t WindowDistance(const uint64_t left, const uint64_t lo, const uint64_t hi)
		{
			return left < lo ? lo - left : (left > hi ? left - hi : 0);
		}

		// 重心の 30 bit の Morton 符号(各軸 10 bit。箱で正規化)。連結でない節を空間の近さで並べるのに使う。
		[[nodiscard]] uint32_t MortonCode(const float* p, const std::array<float, 3>& lo, const std::array<float, 3>& scale)
		{
			uint32_t code{ 0 };
			std::array<uint32_t, 3> q{};
			for (uint32_t a = 0; a < 3; ++a)
			{
				const float t{ (p[a] - lo[a]) * scale[a] };
				q[a] = static_cast<uint32_t>(std::clamp(t, 0.0f, 1023.0f));
			}
			for (uint32_t bit = 0; bit < 10; ++bit)
			{
				for (uint32_t a = 0; a < 3; ++a)
				{
					code |= ((q[a] >> bit) & 1u) << (bit * 3 + a);
				}
			}
			return code;
		}

		// 重い辺の対を縮める(相手は重みの和が maxNodeWeight 以下の未使用の隣のうち辺の重みが最大のもの)。隣で縮められなかった節は、
		// 重心があれば空間の順(Morton)で隣どうしを対にする(連結でない部品が多いグラフでも粗くなる。辺は足さない)。coarseOf = 細かい節 → 粗い節。
		[[nodiscard]] PartitionGraph Coarsen(const PartitionGraph& graph, const uint64_t maxNodeWeight, std::vector<uint32_t>& coarseOf)
		{
			const uint32_t n{ graph.NodeCount() };
			std::vector<uint32_t> match(n, kNone);
			for (uint32_t u = 0; u < n; ++u)
			{
				if (match[u] != kNone)
				{
					continue;
				}
				uint32_t best{ kNone };
				uint32_t bestWeight{ 0 };
				for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
				{
					const uint32_t v{ graph.neighbors[e] };
					if (v == u || match[v] != kNone || static_cast<uint64_t>(graph.nodeWeights[u]) + graph.nodeWeights[v] > maxNodeWeight)
					{
						continue;
					}
					if (graph.edgeWeights[e] > bestWeight || (graph.edgeWeights[e] == bestWeight && v < best))
					{
						best = v;
						bestWeight = graph.edgeWeights[e];
					}
				}
				if (best != kNone)
				{
					match[u] = best;
					match[best] = u;
				}
			}
			if (!graph.centroids.empty())
			{
				std::vector<uint32_t> single{};
				std::array<float, 3> boxLo{ FLT_MAX, FLT_MAX, FLT_MAX };
				std::array<float, 3> boxHi{ -FLT_MAX, -FLT_MAX, -FLT_MAX };
				for (uint32_t u = 0; u < n; ++u)
				{
					if (match[u] == kNone)
					{
						single.push_back(u);
						for (uint32_t a = 0; a < 3; ++a)
						{
							boxLo[a] = std::min(boxLo[a], graph.centroids[size_t{ u } * 3 + a]);
							boxHi[a] = std::max(boxHi[a], graph.centroids[size_t{ u } * 3 + a]);
						}
					}
				}
				if (single.size() > 1)
				{
					std::array<float, 3> scale{};
					for (uint32_t a = 0; a < 3; ++a)
					{
						scale[a] = boxHi[a] > boxLo[a] ? 1023.0f / (boxHi[a] - boxLo[a]) : 0.0f;
					}
					std::vector<std::pair<uint32_t, uint32_t>> keyed{};
					keyed.reserve(single.size());
					for (const uint32_t u : single)
					{
						keyed.emplace_back(MortonCode(&graph.centroids[size_t{ u } * 3], boxLo, scale), u);
					}
					std::sort(keyed.begin(), keyed.end());
					for (size_t i = 0; i + 1 < keyed.size(); ++i)
					{
						const uint32_t a{ keyed[i].second };
						const uint32_t b{ keyed[i + 1].second };
						if (match[a] == kNone && match[b] == kNone
							&& static_cast<uint64_t>(graph.nodeWeights[a]) + graph.nodeWeights[b] <= maxNodeWeight)
						{
							match[a] = b;
							match[b] = a;
							++i;
						}
					}
				}
			}
			coarseOf.assign(n, kNone);
			std::vector<uint32_t> members{}; // 粗い節ごとに 2 つ(相手が無ければ同じ節を 2 回)
			members.reserve(size_t{ n } * 2);
			uint32_t coarseCount{ 0 };
			for (uint32_t u = 0; u < n; ++u)
			{
				if (coarseOf[u] != kNone)
				{
					continue;
				}
				const uint32_t partner{ match[u] != kNone ? match[u] : u };
				coarseOf[u] = coarseCount;
				coarseOf[partner] = coarseCount;
				members.push_back(u);
				members.push_back(partner);
				++coarseCount;
			}
			PartitionGraph coarse{};
			coarse.offsets.assign(size_t{ coarseCount } + 1, 0);
			coarse.nodeWeights.assign(coarseCount, 0);
			const bool hasCentroids{ !graph.centroids.empty() };
			if (hasCentroids)
			{
				coarse.centroids.assign(size_t{ coarseCount } * 3, 0.0f);
			}
			std::vector<uint32_t> slot(coarseCount, kNone);
			for (uint32_t c = 0; c < coarseCount; ++c)
			{
				const uint32_t a{ members[size_t{ c } * 2] };
				const uint32_t b{ members[size_t{ c } * 2 + 1] };
				const uint32_t memberCount{ a == b ? 1u : 2u };
				const size_t begin{ coarse.neighbors.size() };
				uint64_t weight{ 0 };
				for (uint32_t m = 0; m < memberCount; ++m)
				{
					weight += graph.nodeWeights[m == 0 ? a : b];
				}
				coarse.nodeWeights[c] = static_cast<uint32_t>(std::min<uint64_t>(weight, UINT32_MAX));
				if (hasCentroids)
				{
					for (uint32_t axis = 0; axis < 3; ++axis)
					{
						const double wa{ static_cast<double>(std::max(graph.nodeWeights[a], 1u)) };
						const double wb{ memberCount == 2 ? static_cast<double>(std::max(graph.nodeWeights[b], 1u)) : 0.0 };
						const double sum{ graph.centroids[size_t{ a } * 3 + axis] * wa + (memberCount == 2 ? graph.centroids[size_t{ b } * 3 + axis] * wb : 0.0) };
						coarse.centroids[size_t{ c } * 3 + axis] = static_cast<float>(sum / (wa + wb));
					}
				}
				for (uint32_t m = 0; m < memberCount; ++m)
				{
					const uint32_t u{ m == 0 ? a : b };
					for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
					{
						const uint32_t cv{ coarseOf[graph.neighbors[e]] };
						if (cv == c)
						{
							continue;
						}
						const uint32_t s{ slot[cv] };
						if (s != kNone && s >= begin && s < coarse.neighbors.size() && coarse.neighbors[s] == cv)
						{
							coarse.edgeWeights[s] += graph.edgeWeights[e];
						}
						else
						{
							slot[cv] = static_cast<uint32_t>(coarse.neighbors.size());
							coarse.neighbors.push_back(cv);
							coarse.edgeWeights.push_back(graph.edgeWeights[e]);
						}
					}
				}
				coarse.offsets[size_t{ c } + 1] = static_cast<uint32_t>(coarse.neighbors.size());
			}
			return coarse;
		}

		// 節 u を反対側へ移したときに減る切った辺の重み(正 = 減る)。
		[[nodiscard]] int64_t GainOf(const PartitionGraph& graph, const std::vector<uint8_t>& side, const uint32_t u)
		{
			int64_t gain{ 0 };
			for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
			{
				gain += side[graph.neighbors[e]] != side[u] ? static_cast<int64_t>(graph.edgeWeights[e]) : -static_cast<int64_t>(graph.edgeWeights[e]);
			}
			return gain;
		}

		// 境界の節の移動で切った辺の重みを減らす(Fiduccia–Mattheyses)。1 回の見直しでは各節を高々 1 回動かし、負の利得の移動も試して、
		// 最も良かった時点(範囲からの距離が最小、同じなら切った辺が最小)まで戻す。範囲の外にいる間は重い側からだけ動かす。
		void Refine(const PartitionGraph& graph, std::vector<uint8_t>& side, const uint64_t lo, const uint64_t hi)
		{
			const uint32_t n{ graph.NodeCount() };
			if (n < 2)
			{
				return;
			}
			uint64_t left{ 0 };
			for (uint32_t u = 0; u < n; ++u)
			{
				left += side[u] == 0 ? graph.nodeWeights[u] : 0u;
			}
			std::vector<int64_t> gain(n, 0);
			std::vector<uint8_t> locked(n, 0);
			std::vector<uint8_t> queued(n, 0);
			std::array<std::set<GainKey>, 2> queue{};
			std::vector<uint32_t> moves{};
			const uint32_t patience{ std::max<uint32_t>(32u, n / 32u) };
			// 範囲の外へ一時的に出てよい量(節 1 個分)。範囲がぴったりのときも左右の交換(出る → 戻る)で動ける。最良の記録は範囲に近い方を優先する。
			const uint64_t slack{ *std::max_element(graph.nodeWeights.begin(), graph.nodeWeights.end()) };
			for (uint32_t pass = 0; pass < kRefinePasses; ++pass)
			{
				queue[0].clear();
				queue[1].clear();
				std::fill(locked.begin(), locked.end(), uint8_t{ 0 });
				std::fill(queued.begin(), queued.end(), uint8_t{ 0 });
				int64_t cut{ 0 };
				for (uint32_t u = 0; u < n; ++u)
				{
					gain[u] = GainOf(graph, side, u);
					bool boundary{ false };
					for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
					{
						if (side[graph.neighbors[e]] != side[u])
						{
							boundary = true;
							cut += graph.neighbors[e] > u ? static_cast<int64_t>(graph.edgeWeights[e]) : 0;
						}
					}
					if (boundary)
					{
						queue[side[u]].insert({ -gain[u], u });
						queued[u] = 1;
					}
				}
				const uint64_t startDistance{ WindowDistance(left, lo, hi) };
				uint64_t bestDistance{ startDistance };
				int64_t bestCut{ cut };
				size_t bestMoves{ 0 };
				uint32_t sinceBest{ 0 };
				moves.clear();
				while (true)
				{
					const uint64_t distance{ WindowDistance(left, lo, hi) };
					uint32_t pick{ kNone };
					int64_t pickGain{ std::numeric_limits<int64_t>::min() };
					// 範囲から slack 以内に留まる移動か、範囲へ近づく移動だけ(範囲外の間は重い側からだけ)。
					const auto acceptable = [&](const uint32_t u)
					{
						const uint64_t w{ graph.nodeWeights[u] };
						const uint64_t newLeft{ side[u] == 0 ? left - w : left + w };
						const uint64_t newDistance{ WindowDistance(newLeft, lo, hi) };
						return newDistance <= slack || newDistance < distance;
					};
					for (uint8_t s = 0; s < 2; ++s)
					{
						if ((left < lo && s == 0) || (left > hi && s == 1))
						{
							continue;
						}
						uint32_t scanned{ 0 };
						for (auto it = queue[s].begin(); it != queue[s].end() && scanned < kRefineCandidateScan; ++it, ++scanned)
						{
							if (!acceptable(it->second))
							{
								continue;
							}
							if (-it->first > pickGain || (-it->first == pickGain && it->second < pick))
							{
								pick = it->second;
								pickGain = -it->first;
							}
							break;
						}
					}
					if (pick == kNone && distance != 0)
					{
						// 重い側に動かせる境界の節が無い(連結でない部品など)。重い側の全部の節から利得が最大のものを選ぶ。
						const uint8_t heavy{ left > hi ? uint8_t{ 0 } : uint8_t{ 1 } };
						for (uint32_t u = 0; u < n; ++u)
						{
							if (locked[u] == 0 && side[u] == heavy && acceptable(u) && (pick == kNone || gain[u] > pickGain))
							{
								pick = u;
								pickGain = gain[u];
							}
						}
					}
					if (pick == kNone)
					{
						break;
					}
					const uint8_t from{ side[pick] };
					if (queued[pick] != 0)
					{
						queue[from].erase({ -gain[pick], pick });
						queued[pick] = 0;
					}
					locked[pick] = 1;
					side[pick] = static_cast<uint8_t>(from ^ 1u);
					left = from == 0 ? left - graph.nodeWeights[pick] : left + graph.nodeWeights[pick];
					cut -= gain[pick];
					moves.push_back(pick);
					for (uint32_t e = graph.offsets[pick]; e < graph.offsets[pick + 1]; ++e)
					{
						const uint32_t v{ graph.neighbors[e] };
						if (locked[v] != 0)
						{
							continue;
						}
						const int64_t w{ static_cast<int64_t>(graph.edgeWeights[e]) };
						if (queued[v] != 0)
						{
							queue[side[v]].erase({ -gain[v], v });
						}
						// 移した節と同じ側になった隣はその辺が切れなくなる(動かすと切れる)= 利得 −2w、反対側の隣は辺が切れた = +2w。
						gain[v] += side[v] == side[pick] ? -2 * w : 2 * w;
						queue[side[v]].insert({ -gain[v], v });
						queued[v] = 1;
					}
					const uint64_t newDistance{ WindowDistance(left, lo, hi) };
					if (newDistance < bestDistance || (newDistance == bestDistance && cut < bestCut))
					{
						bestDistance = newDistance;
						bestCut = cut;
						bestMoves = moves.size();
						sinceBest = 0;
					}
					else if (++sinceBest > patience)
					{
						break;
					}
				}
				for (size_t i = moves.size(); i > bestMoves; --i)
				{
					const uint32_t u{ moves[i - 1] };
					side[u] = static_cast<uint8_t>(side[u] ^ 1u);
					left = side[u] == 0 ? left + graph.nodeWeights[u] : left - graph.nodeWeights[u];
				}
				if (bestMoves == 0)
				{
					break;
				}
			}
		}

		// 節 seed から、つながりの強い隣を順に左へ入れて、左の重みが範囲の中ほどに届くまで育てる。育つ先が無くなったら(連結でない)、
		// 領域の重心に最も近い節(重心が無ければ番号の小さい節)から続ける。
		[[nodiscard]] std::vector<uint8_t> GrowRegion(const PartitionGraph& graph, const uint32_t seed, const uint64_t lo, const uint64_t hi)
		{
			const uint32_t n{ graph.NodeCount() };
			std::vector<uint8_t> side(n, 1);
			std::vector<int64_t> connection(n, 0);
			std::vector<uint8_t> inFrontier(n, 0);
			std::set<GainKey> frontier{};
			const uint64_t target{ lo + (hi - lo) / 2 };
			const bool hasCentroids{ !graph.centroids.empty() };
			std::array<double, 3> centroidSum{ 0.0, 0.0, 0.0 };
			double centroidWeight{ 0.0 };
			uint64_t left{ 0 };
			uint32_t added{ 0 };
			uint32_t lastAdded{ kNone };
			const auto add = [&](const uint32_t u)
			{
				if (inFrontier[u] != 0)
				{
					frontier.erase({ -connection[u], u });
					inFrontier[u] = 0;
				}
				side[u] = 0;
				left += graph.nodeWeights[u];
				++added;
				lastAdded = u;
				if (hasCentroids)
				{
					const double w{ static_cast<double>(std::max(graph.nodeWeights[u], 1u)) };
					for (uint32_t a = 0; a < 3; ++a)
					{
						centroidSum[a] += graph.centroids[size_t{ u } * 3 + a] * w;
					}
					centroidWeight += w;
				}
				for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
				{
					const uint32_t v{ graph.neighbors[e] };
					if (side[v] == 0)
					{
						continue;
					}
					if (inFrontier[v] != 0)
					{
						frontier.erase({ -connection[v], v });
					}
					connection[v] += graph.edgeWeights[e];
					frontier.insert({ -connection[v], v });
					inFrontier[v] = 1;
				}
			};
			add(seed);
			while (left < target && added < n)
			{
				uint32_t next{ kNone };
				if (!frontier.empty())
				{
					next = frontier.begin()->second;
				}
				else
				{
					double bestDistance{ std::numeric_limits<double>::max() };
					for (uint32_t u = 0; u < n; ++u)
					{
						if (side[u] == 0)
						{
							continue;
						}
						if (!hasCentroids)
						{
							next = u;
							break;
						}
						double d{ 0.0 };
						for (uint32_t a = 0; a < 3; ++a)
						{
							const double delta{ graph.centroids[size_t{ u } * 3 + a] - centroidSum[a] / centroidWeight };
							d += delta * delta;
						}
						if (d < bestDistance)
						{
							bestDistance = d;
							next = u;
						}
					}
				}
				if (next == kNone)
				{
					break;
				}
				if (left + graph.nodeWeights[next] > hi && left >= lo)
				{
					break;
				}
				add(next);
			}
			if (added == n && lastAdded != kNone)
			{
				side[lastAdded] = 1; // 両側を空にしない
			}
			return side;
		}

		// 幅優先で seed から最も遠い節(到達できる範囲で。同じ距離なら番号の小さい節)。
		[[nodiscard]] uint32_t FarthestNode(const PartitionGraph& graph, const uint32_t seed)
		{
			const uint32_t n{ graph.NodeCount() };
			std::vector<uint32_t> distance(n, kNone);
			std::deque<uint32_t> queue{ seed };
			distance[seed] = 0;
			uint32_t farthest{ seed };
			while (!queue.empty())
			{
				const uint32_t u{ queue.front() };
				queue.pop_front();
				if (distance[u] > distance[farthest] || (distance[u] == distance[farthest] && u < farthest))
				{
					farthest = u;
				}
				for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
				{
					const uint32_t v{ graph.neighbors[e] };
					if (distance[v] == kNone)
					{
						distance[v] = distance[u] + 1;
						queue.push_back(v);
					}
				}
			}
			return farthest;
		}

		// 節の部分集合が作るグラフ(節の番号は nodes の並び)。
		[[nodiscard]] PartitionGraph InducedSubgraph(const PartitionGraph& graph, const std::vector<uint32_t>& nodes, std::vector<uint32_t>& localOf)
		{
			for (uint32_t i = 0; i < nodes.size(); ++i)
			{
				localOf[nodes[i]] = i;
			}
			PartitionGraph sub{};
			sub.offsets.assign(nodes.size() + 1, 0);
			sub.nodeWeights.resize(nodes.size());
			const bool hasCentroids{ !graph.centroids.empty() };
			if (hasCentroids)
			{
				sub.centroids.resize(nodes.size() * 3);
			}
			for (uint32_t i = 0; i < nodes.size(); ++i)
			{
				const uint32_t u{ nodes[i] };
				sub.nodeWeights[i] = graph.nodeWeights[u];
				if (hasCentroids)
				{
					std::memcpy(&sub.centroids[size_t{ i } * 3], &graph.centroids[size_t{ u } * 3], sizeof(float) * 3);
				}
				for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
				{
					const uint32_t local{ localOf[graph.neighbors[e]] };
					if (local != kNone)
					{
						sub.neighbors.push_back(local);
						sub.edgeWeights.push_back(graph.edgeWeights[e]);
					}
				}
				sub.offsets[size_t{ i } + 1] = static_cast<uint32_t>(sub.neighbors.size());
			}
			for (const uint32_t u : nodes)
			{
				localOf[u] = kNone;
			}
			return sub;
		}

		// 再帰的な二分割の 1 段: 見積もりの塊の数 k から左の重みの範囲を決め、各側がそれぞれの塊の数の上限に収まるよう狭める。
		void SplitWindow(const uint64_t total, const uint64_t k, const uint64_t maxPartWeight, uint64_t& lo, uint64_t& hi)
		{
			const uint64_t leftParts{ k / 2 };
			const uint64_t rightParts{ k - leftParts };
			const uint64_t target{ (total * leftParts + k / 2) / k };
			const uint64_t tolerance{ std::max<uint64_t>(1, total / 32) };
			lo = target > tolerance ? target - tolerance : 1;
			hi = std::min(total - 1, target + tolerance);
			const uint64_t capLo{ total > rightParts * maxPartWeight ? total - rightParts * maxPartWeight : 0 };
			const uint64_t capHi{ leftParts * maxPartWeight };
			if (std::max(lo, capLo) <= std::min(hi, capHi))
			{
				lo = std::max(lo, capLo);
				hi = std::min(hi, capHi);
			}
		}

		// 側で分ける(並びは保つ)。片側が空になったら(BisectGraph は節が 2 つ以上なら空にしないが、念のため)半分で切る。
		void SplitBySide(const std::vector<uint32_t>& nodes, const std::vector<uint8_t>& side, std::vector<uint32_t>& left, std::vector<uint32_t>& right)
		{
			left.clear();
			right.clear();
			for (uint32_t i = 0; i < nodes.size(); ++i)
			{
				(side[i] == 0 ? left : right).push_back(nodes[i]);
			}
			if (left.empty() || right.empty())
			{
				left.assign(nodes.begin(), nodes.begin() + static_cast<std::ptrdiff_t>(nodes.size() / 2));
				right.assign(nodes.begin() + static_cast<std::ptrdiff_t>(nodes.size() / 2), nodes.end());
			}
		}
	}

	uint64_t CutWeight(const PartitionGraph& graph, const std::vector<uint8_t>& side)
	{
		uint64_t cut{ 0 };
		for (uint32_t u = 0; u < graph.NodeCount(); ++u)
		{
			for (uint32_t e = graph.offsets[u]; e < graph.offsets[u + 1]; ++e)
			{
				const uint32_t v{ graph.neighbors[e] };
				cut += (v > u && side[v] != side[u]) ? graph.edgeWeights[e] : 0u;
			}
		}
		return cut;
	}

	bool IsMetisAvailable() noexcept
	{
#if ZEN_WITH_METIS
		return true;
#else
		return false;
#endif
	}

#if ZEN_WITH_METIS
	namespace
	{
		// §100: METIS_PartGraphRecursive の 2 分割。左の目標 = 窓の中央 ÷ 全体、許容 = 窓の端 ÷ 目標(1.001 以上)。
		// 失敗(METIS_ERROR*)なら空を返し、呼び出し側が自前に落とす。
		[[nodiscard]] std::vector<uint8_t> BisectGraphMetis(const PartitionGraph& graph, const uint64_t minLeftWeight, const uint64_t maxLeftWeight,
			const uint64_t total)
		{
			const uint32_t n{ graph.NodeCount() };
			std::vector<idx_t> xadj(graph.offsets.begin(), graph.offsets.end());
			std::vector<idx_t> adjncy(graph.neighbors.begin(), graph.neighbors.end());
			std::vector<idx_t> adjwgt{};
			adjwgt.reserve(graph.edgeWeights.size());
			for (const uint32_t w : graph.edgeWeights)
			{
				adjwgt.push_back(static_cast<idx_t>(std::max<uint32_t>(1, std::min<uint32_t>(w, 0x3FFFFFFFu))));
			}
			std::vector<idx_t> vwgt{};
			vwgt.reserve(n);
			for (const uint32_t w : graph.nodeWeights)
			{
				vwgt.push_back(static_cast<idx_t>(std::max<uint32_t>(1, std::min<uint32_t>(w, 0x3FFFFFFFu))));
			}
			const double target{ std::clamp(0.5 * static_cast<double>(minLeftWeight + maxLeftWeight) / static_cast<double>(std::max<uint64_t>(1, total)), 0.01, 0.99) };
			const double slack{ std::max(1.001, static_cast<double>(maxLeftWeight) / std::max(1.0, target * static_cast<double>(total))) };
			idx_t nvtxs{ static_cast<idx_t>(n) };
			idx_t ncon{ 1 };
			idx_t nparts{ 2 };
			real_t tpwgts[2]{ static_cast<real_t>(target), static_cast<real_t>(1.0 - target) };
			real_t ubvec{ static_cast<real_t>(std::min(slack, 1.5)) };
			idx_t options[METIS_NOPTIONS];
			METIS_SetDefaultOptions(options);
			options[METIS_OPTION_SEED] = 0;
			options[METIS_OPTION_NUMBERING] = 0;
			options[METIS_OPTION_OBJTYPE] = METIS_OBJTYPE_CUT;
			idx_t edgecut{ 0 };
			std::vector<idx_t> result(n, 0);
			const int32_t status{ METIS_PartGraphRecursive(&nvtxs, &ncon, xadj.data(), adjncy.data(), vwgt.data(), nullptr, adjwgt.empty() ? nullptr : adjwgt.data(),
				&nparts, tpwgts, &ubvec, options, &edgecut, result.data()) };
			if (status != METIS_OK)
			{
				return {};
			}
			std::vector<uint8_t> side(n);
			for (uint32_t u = 0; u < n; ++u)
			{
				side[u] = result[u] == 0 ? uint8_t{ 0 } : uint8_t{ 1 };
			}
			return side;
		}
	}
#endif

	std::vector<uint8_t> BisectGraph(const PartitionGraph& graph, uint64_t minLeftWeight, uint64_t maxLeftWeight, const GraphPartitionBackend backend)
	{
		const uint32_t n{ graph.NodeCount() };
		if (n < 2)
		{
			return std::vector<uint8_t>(n, 0);
		}
		minLeftWeight = std::min(minLeftWeight, maxLeftWeight);
		const uint64_t total{ TotalWeight(graph) };
#if ZEN_WITH_METIS
		if (backend == GraphPartitionBackend::Metis)
		{
			std::vector<uint8_t> side{ BisectGraphMetis(graph, minLeftWeight, maxLeftWeight, total) };
			if (!side.empty())
			{
				const size_t leftCount{ static_cast<size_t>(std::count(side.begin(), side.end(), uint8_t{ 0 })) };
				if (leftCount == 0)
				{
					side[0] = 0;
				}
				else if (leftCount == side.size())
				{
					side[side.size() - 1] = 1;
				}
				return side;
			}
		}
#else
		(void)backend;
#endif
		// 粗くする(参照が動かないよう deque に積む)。
		std::deque<PartitionGraph> levels{};
		std::deque<std::vector<uint32_t>> maps{};
		const PartitionGraph* current{ &graph };
		const uint64_t maxNodeWeight{ std::max<uint64_t>(1, total * 3 / (2 * kCoarsenTo)) };
		while (current->NodeCount() > kCoarsenTo)
		{
			std::vector<uint32_t> map{};
			PartitionGraph coarse{ Coarsen(*current, maxNodeWeight, map) };
			if (static_cast<double>(coarse.NodeCount()) > static_cast<double>(current->NodeCount()) * kMinCoarsenRatio)
			{
				break;
			}
			levels.push_back(std::move(coarse));
			maps.push_back(std::move(map));
			current = &levels.back();
		}
		// 最も粗いグラフを、いくつかの種から育てて分け、境界を移して良いものを選ぶ。
		const PartitionGraph& coarsest{ *current };
		const uint32_t coarseCount{ coarsest.NodeCount() };
		std::vector<uint32_t> seeds{};
		const uint32_t far1{ FarthestNode(coarsest, 0) };
		const uint32_t far2{ FarthestNode(coarsest, far1) };
		for (const uint32_t seed : { far1, far2, 0u, coarseCount / 2 })
		{
			if (std::find(seeds.begin(), seeds.end(), seed) == seeds.end())
			{
				seeds.push_back(seed);
			}
		}
		std::vector<uint8_t> side{};
		uint64_t bestDistance{ UINT64_MAX };
		uint64_t bestCut{ UINT64_MAX };
		for (const uint32_t seed : seeds)
		{
			std::vector<uint8_t> candidate{ GrowRegion(coarsest, seed, minLeftWeight, maxLeftWeight) };
			Refine(coarsest, candidate, minLeftWeight, maxLeftWeight);
			uint64_t left{ 0 };
			for (uint32_t u = 0; u < coarseCount; ++u)
			{
				left += candidate[u] == 0 ? coarsest.nodeWeights[u] : 0u;
			}
			const uint64_t distance{ WindowDistance(left, minLeftWeight, maxLeftWeight) };
			const uint64_t cut{ CutWeight(coarsest, candidate) };
			if (distance < bestDistance || (distance == bestDistance && cut < bestCut))
			{
				bestDistance = distance;
				bestCut = cut;
				side = std::move(candidate);
			}
		}
		// 細かい段へ戻しながら境界を移す。
		for (size_t level = levels.size(); level > 0; --level)
		{
			const PartitionGraph& fine{ level >= 2 ? levels[level - 2] : graph };
			const std::vector<uint32_t>& map{ maps[level - 1] };
			std::vector<uint8_t> fineSide(fine.NodeCount());
			for (uint32_t u = 0; u < fine.NodeCount(); ++u)
			{
				fineSide[u] = side[map[u]];
			}
			Refine(fine, fineSide, minLeftWeight, maxLeftWeight);
			side = std::move(fineSide);
		}
		// 両側を空にしない。
		const size_t leftCount{ static_cast<size_t>(std::count(side.begin(), side.end(), uint8_t{ 0 })) };
		if (leftCount == 0)
		{
			side[0] = 0;
		}
		else if (leftCount == side.size())
		{
			side[side.size() - 1] = 1;
		}
		return side;
	}

	std::vector<uint32_t> PartitionGraphRecursive(const PartitionGraph& graph, const uint32_t partCount, const uint32_t maxPartSize,
		uint32_t& outPartCount, const GraphPartitionBackend backend)
	{
		const uint32_t n{ graph.NodeCount() };
		std::vector<uint32_t> part(n, kNone);
		outPartCount = 0;
		if (n == 0)
		{
			return part;
		}
		const uint64_t maxSize{ std::max(1u, maxPartSize) };
		std::vector<uint32_t> localOf(n, kNone);
		// (節の並び, この塊を分ける数)。子の数は親の ⌊k/2⌋ : ⌈k/2⌉ を引き継ぐ(全体で partCount 個に近づける)。
		std::vector<std::pair<std::vector<uint32_t>, uint64_t>> stack{};
		stack.emplace_back(std::vector<uint32_t>(n), std::max<uint64_t>({ 1, partCount, (n + maxSize - 1) / maxSize }));
		std::iota(stack.back().first.begin(), stack.back().first.end(), 0u);
		std::vector<uint32_t> left{};
		std::vector<uint32_t> right{};
		while (!stack.empty())
		{
			std::vector<uint32_t> nodes{ std::move(stack.back().first) };
			uint64_t k{ stack.back().second };
			stack.pop_back();
			if (k <= 1 && nodes.size() <= maxSize)
			{
				for (const uint32_t u : nodes)
				{
					part[u] = outPartCount;
				}
				++outPartCount;
				continue;
			}
			k = std::max<uint64_t>({ 2, k, (nodes.size() + maxSize - 1) / maxSize });
			uint64_t lo{ 0 };
			uint64_t hi{ 0 };
			SplitWindow(nodes.size(), k, maxSize, lo, hi);
			const PartitionGraph sub{ InducedSubgraph(graph, nodes, localOf) };
			SplitBySide(nodes, BisectGraph(sub, lo, hi, backend), left, right);
			stack.emplace_back(right, k - k / 2);
			stack.emplace_back(left, k / 2);
		}
		return part;
	}

	std::vector<uint32_t> PartitionGraphKway(const PartitionGraph& graph, const uint32_t partCount, const uint32_t maxPartSize, uint32_t& outPartCount)
	{
#if ZEN_WITH_METIS
		const uint32_t n{ graph.NodeCount() };
		outPartCount = 0;
		std::vector<uint32_t> part(n, kNone);
		if (n == 0)
		{
			return part;
		}
		const uint32_t maxSize{ std::max(1u, maxPartSize) };
		const uint32_t k{ std::max<uint32_t>({ 1, partCount, (n + maxSize - 1) / maxSize }) };
		if (k < 2 || n < 2)
		{
			std::fill(part.begin(), part.end(), 0u);
			outPartCount = 1;
			return part;
		}
		// METIS の k-way。節の重みは全部 1(呼び出し側の契約)。許容 = 上限 ÷ 平均(1.03 以上)。
		std::vector<idx_t> xadj(graph.offsets.begin(), graph.offsets.end());
		std::vector<idx_t> adjncy(graph.neighbors.begin(), graph.neighbors.end());
		std::vector<idx_t> adjwgt{};
		adjwgt.reserve(graph.edgeWeights.size());
		for (const uint32_t w : graph.edgeWeights)
		{
			adjwgt.push_back(static_cast<idx_t>(std::max<uint32_t>(1, std::min<uint32_t>(w, 0x3FFFFFFFu))));
		}
		idx_t nvtxs{ static_cast<idx_t>(n) };
		idx_t ncon{ 1 };
		idx_t nparts{ static_cast<idx_t>(k) };
		real_t ubvec{ static_cast<real_t>(std::max(1.03, static_cast<double>(maxSize) * static_cast<double>(k) / static_cast<double>(n))) };
		idx_t options[METIS_NOPTIONS];
		METIS_SetDefaultOptions(options);
		options[METIS_OPTION_SEED] = 0;
		options[METIS_OPTION_NUMBERING] = 0;
		options[METIS_OPTION_OBJTYPE] = METIS_OBJTYPE_CUT;
		idx_t edgecut{ 0 };
		std::vector<idx_t> result(n, 0);
		const int32_t status{ METIS_PartGraphKway(&nvtxs, &ncon, xadj.data(), adjncy.data(), nullptr, nullptr, adjwgt.empty() ? nullptr : adjwgt.data(),
			&nparts, nullptr, &ubvec, options, &edgecut, result.data()) };
		if (status != METIS_OK)
		{
			return PartitionGraphRecursive(graph, partCount, maxPartSize, outPartCount, GraphPartitionBackend::Metis);
		}
		// 塊ごとに節を集め、上限を超えた塊だけ再帰的な二分割で分け直す(番号は塊の昇順 → 分け直しの深さ優先)。
		std::vector<std::vector<uint32_t>> members(k);
		for (uint32_t u = 0; u < n; ++u)
		{
			const idx_t p{ result[u] };
			members[static_cast<size_t>(std::clamp<idx_t>(p, 0, static_cast<idx_t>(k) - 1))].push_back(u);
		}
		std::vector<uint32_t> localOf(n, kNone);
		for (const std::vector<uint32_t>& nodes : members)
		{
			if (nodes.empty())
			{
				continue;
			}
			if (nodes.size() <= maxSize)
			{
				for (const uint32_t u : nodes)
				{
					part[u] = outPartCount;
				}
				++outPartCount;
				continue;
			}
			const PartitionGraph sub{ InducedSubgraph(graph, nodes, localOf) };
			uint32_t subCount{ 0 };
			const std::vector<uint32_t> subPart{ PartitionGraphRecursive(sub, static_cast<uint32_t>((nodes.size() + maxSize - 1) / maxSize), maxSize, subCount,
				GraphPartitionBackend::Metis) };
			for (size_t i = 0; i < nodes.size(); ++i)
			{
				part[nodes[i]] = outPartCount + subPart[i];
			}
			outPartCount += subCount;
		}
		return part;
#else
		return PartitionGraphRecursive(graph, partCount, maxPartSize, outPartCount, GraphPartitionBackend::Own);
#endif
	}

	GraphCutClusters BuildGraphCutClusters(const std::vector<uint32_t>& indices, const float* positions, const size_t positionStride,
		const size_t vertexCount, const GraphCutClusterSettings& settings)
	{
		GraphCutClusters out{};
		const uint32_t triangleCount{ static_cast<uint32_t>(indices.size() / 3) };
		if (triangleCount == 0)
		{
			return out;
		}
		const size_t strideFloats{ positionStride / sizeof(float) };
		// 位置の代表(同じ位置の頂点 = 継ぎ目の複製は同じ代表)。並べ替えて同じ位置の先頭を代表にする。
		std::vector<uint32_t> canonical(vertexCount);
		{
			const auto keyOf = [&](const uint32_t v)
			{
				std::array<uint32_t, 3> key{};
				std::memcpy(key.data(), positions + v * strideFloats, sizeof(key));
				return key;
			};
			std::vector<uint32_t> order(vertexCount);
			std::iota(order.begin(), order.end(), 0u);
			std::sort(order.begin(), order.end(), [&](const uint32_t a, const uint32_t b)
			{
				const std::array<uint32_t, 3> ka{ keyOf(a) };
				const std::array<uint32_t, 3> kb{ keyOf(b) };
				return ka != kb ? ka < kb : a < b;
			});
			for (size_t i = 0; i < order.size(); ++i)
			{
				canonical[order[i]] = (i > 0 && keyOf(order[i]) == keyOf(order[i - 1])) ? canonical[order[i - 1]] : order[i];
			}
		}
		// 三角形の双対グラフ: 位置で同じ辺を持つ三角形を重み 1 で結ぶ(3 枚以上が共有する辺は並びの隣どうしを結ぶ)。
		PartitionGraph dual{};
		{
			std::vector<std::pair<uint64_t, uint32_t>> edges{};
			edges.reserve(indices.size());
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					const uint32_t a{ canonical[indices[t * 3 + c]] };
					const uint32_t b{ canonical[indices[t * 3 + (c + 1) % 3]] };
					if (a != b)
					{
						edges.emplace_back((static_cast<uint64_t>(std::min(a, b)) << 32) | std::max(a, b), t);
					}
				}
			}
			std::sort(edges.begin(), edges.end());
			std::vector<std::pair<uint32_t, uint32_t>> links{};
			for (size_t i = 0; i + 1 < edges.size(); ++i)
			{
				if (edges[i].first == edges[i + 1].first && edges[i].second != edges[i + 1].second)
				{
					links.emplace_back(edges[i].second, edges[i + 1].second);
					links.emplace_back(edges[i + 1].second, edges[i].second);
				}
			}
			std::sort(links.begin(), links.end());
			dual.offsets.assign(size_t{ triangleCount } + 1, 0);
			for (size_t i = 0; i < links.size(); ++i)
			{
				if (i > 0 && links[i] == links[i - 1])
				{
					++dual.edgeWeights.back(); // 2 辺を共有する三角形の対
					continue;
				}
				dual.neighbors.push_back(links[i].second);
				dual.edgeWeights.push_back(1);
				++dual.offsets[size_t{ links[i].first } + 1];
			}
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				dual.offsets[size_t{ t } + 1] += dual.offsets[t];
			}
			dual.nodeWeights.assign(triangleCount, 1);
			dual.centroids.resize(size_t{ triangleCount } * 3);
			for (uint32_t t = 0; t < triangleCount; ++t)
			{
				for (uint32_t a = 0; a < 3; ++a)
				{
					float sum{ 0.0f };
					for (uint32_t c = 0; c < 3; ++c)
					{
						sum += positions[indices[t * 3 + c] * strideFloats + a];
					}
					dual.centroids[size_t{ t } * 3 + a] = sum / 3.0f;
				}
			}
		}
		// 再帰的な二分割。葉 = 三角形 ≤ maxTriangles かつ 一意頂点 ≤ maxVertices。深さ優先(左から)で出す。
		const float fill{ std::clamp(settings.fillTarget, 0.25f, 1.0f) };
		std::vector<uint32_t> localOf(triangleCount, kNone);
		std::vector<uint32_t> vertexStamp(vertexCount, kNone);
		std::vector<uint32_t> vertexLocal(vertexCount, 0);
		uint32_t stamp{ 0 };
		std::vector<uint32_t> clusterOf(triangleCount, kNone);
		// (三角形の並び, この塊を分ける数。0 = 大きさから見積もる)。子は親の ⌊k/2⌋ : ⌈k/2⌉ を引き継ぐ。
		std::vector<std::pair<std::vector<uint32_t>, uint64_t>> stack{};
		stack.emplace_back(std::vector<uint32_t>(triangleCount), 0);
		std::iota(stack.back().first.begin(), stack.back().first.end(), 0u);
		std::vector<uint32_t> left{};
		std::vector<uint32_t> right{};
		while (!stack.empty())
		{
			std::vector<uint32_t> triangles{ std::move(stack.back().first) };
			const uint64_t inheritedParts{ stack.back().second };
			stack.pop_back();
			++stamp;
			uint32_t uniqueVertices{ 0 };
			for (const uint32_t t : triangles)
			{
				for (uint32_t c = 0; c < 3; ++c)
				{
					const uint32_t v{ indices[t * 3 + c] };
					if (vertexStamp[v] != stamp)
					{
						vertexStamp[v] = stamp;
						vertexLocal[v] = uniqueVertices++;
					}
				}
			}
			if (triangles.size() <= settings.maxTriangles && uniqueVertices <= settings.maxVertices)
			{
				const uint32_t clusterIndex{ static_cast<uint32_t>(out.clusters.size()) };
				GraphCutCluster cluster{};
				cluster.vertexOffset = static_cast<uint32_t>(out.vertices.size());
				cluster.triangleOffset = static_cast<uint32_t>(out.triangles.size());
				cluster.vertexCount = uniqueVertices;
				cluster.triangleCount = static_cast<uint32_t>(triangles.size());
				out.vertices.resize(out.vertices.size() + uniqueVertices);
				for (const uint32_t t : triangles)
				{
					for (uint32_t c = 0; c < 3; ++c)
					{
						const uint32_t v{ indices[t * 3 + c] };
						out.vertices[cluster.vertexOffset + vertexLocal[v]] = v;
						out.triangles.push_back(static_cast<uint8_t>(vertexLocal[v]));
					}
					clusterOf[t] = clusterIndex;
				}
				out.clusters.push_back(cluster);
				continue;
			}
			const uint64_t byTriangles{ static_cast<uint64_t>(std::ceil(static_cast<double>(triangles.size()) / (settings.maxTriangles * fill))) };
			const uint64_t byVertices{ static_cast<uint64_t>(std::ceil(static_cast<double>(uniqueVertices) / (settings.maxVertices * fill))) };
			// 引き継いだ数が 1(なのに収まらない)か 0 なら大きさから見積もり直す。引き継いだ数が見積もりより少ないときも見積もりに合わせる。
			const uint64_t k{ std::max<uint64_t>({ 2, inheritedParts, byTriangles, byVertices }) };
			uint64_t lo{ 0 };
			uint64_t hi{ 0 };
			SplitWindow(triangles.size(), k, settings.maxTriangles, lo, hi);
			const PartitionGraph sub{ InducedSubgraph(dual, triangles, localOf) };
			SplitBySide(triangles, BisectGraph(sub, lo, hi, settings.backend), left, right);
			stack.emplace_back(right, k - k / 2);
			stack.emplace_back(left, k / 2);
		}
		for (uint32_t t = 0; t < triangleCount; ++t)
		{
			for (uint32_t e = dual.offsets[t]; e < dual.offsets[t + 1]; ++e)
			{
				const uint32_t u{ dual.neighbors[e] };
				out.cutEdges += (u > t && clusterOf[u] != clusterOf[t]) ? dual.edgeWeights[e] : 0u;
			}
		}
		return out;
	}
}
