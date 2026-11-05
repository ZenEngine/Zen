#include <ZnRenderer/Pipeline/RenderPipelinePlan.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Logging/Log.h>
#include <algorithm>
#include <unordered_map>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogRenderPipelinePlan, Info, All);

	namespace
	{
		[[nodiscard]] bool OrderLess(const RenderPipelineNodeDeclaration& a, const RenderPipelineNodeDeclaration& b) noexcept
		{
			return RenderPhaseOrderLess(a.phase, a.priority, b.phase, b.priority);
		}

		[[nodiscard]] bool SameOrderKey(const RenderPipelineNodeDeclaration& a, const RenderPipelineNodeDeclaration& b) noexcept
		{
			return a.phase == b.phase && a.priority == b.priority;
		}

		[[nodiscard]] std::u8string ToU8(const StringId id)
		{
			const StringView text{ id.ToString() };
			return std::u8string{ reinterpret_cast<const char8_t*>(text.data()), text.size() };
		}

		struct Edge final
		{
			size_t before{ 0 };
			size_t after{ 0 };
			size_t declaredBy{ 0 }; // 位相逆走のとき外す側(宣言したノード)
		};

		/** before から after へ辺を辿って到達できるか(分岐 b に限る)。 */
		[[nodiscard]] bool Reaches(const std::vector<std::vector<size_t>>& successors, const size_t from, const size_t to)
		{
			std::vector<size_t> stack{ from };
			std::vector<uint8_t> seen(successors.size(), 0);
			while (!stack.empty())
			{
				const size_t i{ stack.back() };
				stack.pop_back();
				if (i == to)
				{
					return true;
				}
				if (seen[i] != 0)
				{
					continue;
				}
				seen[i] = 1;
				for (const size_t s : successors[i])
				{
					stack.push_back(s);
				}
			}
			return false;
		}
	}

	const RenderPipelinePlan::Entry* RenderPipelinePlan::Find(const StringId instanceId) const noexcept
	{
		for (const Entry& entry : entries)
		{
			if (entry.declaration.id == instanceId)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	const RenderPipelinePlan::Entry* RenderPipelinePlan::Find(const IRenderPipelineNode* node) const noexcept
	{
		for (const Entry& entry : entries)
		{
			if (entry.node == node)
			{
				return &entry;
			}
		}
		return nullptr;
	}

	IRenderPipelineNode* RenderPipelinePlan::CapabilityProvider(const StringId capability) const noexcept
	{
		const auto it{ capabilityProviders.find(capability.GetValue()) };
		return it != capabilityProviders.end() ? it->second : nullptr;
	}

	std::unique_ptr<RenderPipelinePlan> RenderPipelinePlan::Compile(const Span<const RenderPipelineNodeCandidate> candidates,
		const Span<const StringId> missingIds)
	{
		std::unique_ptr<RenderPipelinePlan> plan{ std::make_unique<RenderPipelinePlan>() };
		std::vector<Entry>& entries{ plan->entries };
		const auto fail = [&](Entry& entry, std::u8string message)
		{
			if (!entry.enabled)
			{
				return;
			}
			entry.enabled = false;
			ZEN_LOG(LogRenderPipelinePlan, Error, u8"[RenderPipeline] ノード '{Node}' を外しました: {Why}",
				reinterpret_cast<const char8_t*>(entry.declaration.id.ToString().data()), message.c_str());
			plan->errors.push_back(ToU8(entry.declaration.id) + u8": " + message);
		};

		// ---- 0) 登録簿に無かった要求 = 構成エラー(ノードは無いが計画は失敗として記録する)----
		for (const StringId missing : missingIds)
		{
			ZEN_LOG(LogRenderPipelinePlan, Error,
				u8"[RenderPipeline] Recipe のノード '{Id}' は登録簿にありません(Register 漏れ/プラグイン未ロード)",
				reinterpret_cast<const char8_t*>(missing.ToString().data()));
			plan->errors.push_back(ToU8(missing) + u8": 登録簿にありません");
		}

		// ---- 1) 静的宣言の収集(id = instanceId(既定 typeId)、分岐既定 = AfterOutput なら All、それ以外は Main+DebugView)----
		entries.reserve(candidates.size());
		for (size_t i{ 0 }; i < candidates.size(); ++i)
		{
			const RenderPipelineNodeCandidate& candidate{ candidates[i] };
			Entry entry{};
			entry.recipeIndex = static_cast<uint32_t>(i);
			entry.declaration.typeId = candidate.typeId;
			entry.declaration.id = candidate.instanceId.IsValid() ? candidate.instanceId : candidate.typeId;
			RenderPipelineNodeDeclarationBuilder builder{ entry.declaration };
			if (candidate.instance != nullptr)
			{
				candidate.instance->Declare(builder);
			}
			else
			{
				ZEN_CHECK(candidate.describe != nullptr);
				candidate.describe(builder);
			}
			if (!entry.declaration.branchesExplicit)
			{
				entry.declaration.branches = entry.declaration.phase >= RenderPhase::AfterOutput
					? RenderBranchMask::All : RenderBranchMask::MainAndDebugView;
			}
			entries.push_back(std::move(entry));
		}
		const size_t n{ entries.size() };

		// ---- 2) instanceId の重複(後着を外す=Recipe の先頭が真実)----
		for (size_t i{ 0 }; i < n; ++i)
		{
			for (size_t j{ 0 }; j < i; ++j)
			{
				if (entries[j].enabled && entries[j].declaration.id == entries[i].declaration.id)
				{
					fail(entries[i], u8"instanceId が重複しています(同じノードを 2 回積んでいる。同型を複数積むなら Recipe で instanceId を分ける)");
					break;
				}
			}
		}

		// ---- 3) 成果の型指紋(同じ名前は同じ型)と生成相(同じ名前は同じ相)。矛盾した後着を外す ----
		{
			RenderPipelineProductLayout probe{};
			for (Entry& entry : entries)
			{
				if (!entry.enabled)
				{
					continue;
				}
				for (const RenderPipelineProductTypeInfo& info : entry.declaration.productTypes)
				{
					if (!probe.Add(info))
					{
						fail(entry, u8"成果 '" + ToU8(info.name) + u8"' の型指紋(サイズ/整列)が他ノードの宣言と一致しません(同名の別型)");
						break;
					}
				}
			}
		}

		// ---- 4) 分岐ごとの検証と順序付け。外れたノードの成果/能力が消えるので収束まで繰り返す ----
		std::vector<Edge> edges{};
		const auto better = [&](const size_t a, const size_t b)
		{
			const RenderPipelineNodeDeclaration& da{ entries[a].declaration };
			const RenderPipelineNodeDeclaration& db{ entries[b].declaration };
			if (!SameOrderKey(da, db))
			{
				return OrderLess(da, db);
			}
			return entries[a].recipeIndex < entries[b].recipeIndex;
		};
		for (bool changed{ true }; changed;)
		{
			changed = false;
			const size_t errorsBefore{ plan->errors.size() };

			// 4a) producer / provider / modifier 表(enabled のみ)。同じ分岐で重複する producer は後着を外す。
			std::unordered_map<uint32_t, std::vector<size_t>> producerOf{};
			std::unordered_map<uint32_t, std::vector<size_t>> providerOf{};
			std::unordered_map<uint32_t, std::vector<size_t>> modifierOf{}; // Modifies / ModifiesIfPresent(読み手への順序辺に使う)
			std::unordered_map<uint32_t, size_t> byId{};
			for (size_t i{ 0 }; i < n; ++i)
			{
				if (!entries[i].enabled)
				{
					continue;
				}
				byId.emplace(entries[i].declaration.id.GetValue(), i);
				for (const std::vector<StringId>* list : { &entries[i].declaration.modifies, &entries[i].declaration.modifiesIfPresent })
				{
					for (const StringId product : *list)
					{
						modifierOf[product.GetValue()].push_back(i);
					}
				}
				for (const StringId product : entries[i].declaration.produces)
				{
					std::vector<size_t>& list{ producerOf[product.GetValue()] };
					bool conflict{ false };
					for (const size_t other : list)
					{
						if (Overlaps(entries[other].declaration.branches, entries[i].declaration.branches))
						{
							fail(entries[i], u8"成果 '" + ToU8(product) + u8"' の producer が同じ分岐で重複しています('"
								+ ToU8(entries[other].declaration.id) + u8"' が先に生成)。差し替えなら Modifies を使う");
							conflict = true;
							break;
						}
						if (entries[other].declaration.ProducePhaseOf(product) != entries[i].declaration.ProducePhaseOf(product))
						{
							fail(entries[i], u8"成果 '" + ToU8(product) + u8"' の生成相が他分岐の producer '"
								+ ToU8(entries[other].declaration.id) + u8"' と一致しません(ViewPrepare / GraphBuild は成果ごとに 1 つ)");
							conflict = true;
							break;
						}
					}
					if (conflict)
					{
						break;
					}
					list.push_back(i);
				}
				if (!entries[i].enabled)
				{
					continue;
				}
				// 能力はパイプライン単位の singleton(オブジェクトの振る舞い。分岐を跨いで使う: Output の露出解決を
				// DebugView 分岐が呼ぶ等)。provider の重複は分岐に関わらずエラー。
				for (const StringId capability : entries[i].declaration.providesCapabilities)
				{
					std::vector<size_t>& list{ providerOf[capability.GetValue()] };
					if (!list.empty())
					{
						fail(entries[i], u8"能力 '" + ToU8(capability) + u8"' の provider が重複しています('"
							+ ToU8(entries[list.front()].declaration.id) + u8"' が先に提供)");
						break;
					}
					list.push_back(i);
				}
			}

			// 4b) Requires/Modifies/RequiresCapability の充足 — ノードが走る**各分岐**で producer が要る。読む相 >= 生成相。
			const auto producerIn = [&](const StringId product, const RenderBranch branch) -> const Entry*
			{
				const auto it{ producerOf.find(product.GetValue()) };
				if (it == producerOf.end())
				{
					return nullptr;
				}
				for (const size_t producer : it->second)
				{
					if (entries[producer].enabled && Includes(entries[producer].declaration.branches, branch))
					{
						return &entries[producer];
					}
				}
				return nullptr;
			};
			for (Entry& entry : entries)
			{
				if (!entry.enabled)
				{
					continue;
				}
				const RenderPipelineNodeDeclaration& d{ entry.declaration };
				for (uint8_t b{ 0 }; b < kRenderBranchCount && entry.enabled; ++b)
				{
					const RenderBranch branch{ static_cast<RenderBranch>(b) };
					if (!Includes(d.branches, branch))
					{
						continue;
					}
					for (const StringId product : d.required)
					{
						const Entry* const producer{ producerIn(product, branch) };
						if (producer == nullptr)
						{
							fail(entry, u8"必須成果 '" + ToU8(product) + u8"' の producer が分岐 " + RenderBranchName(branch)
								+ u8" にありません(Recipe に生成ノードを足す / Optional にする / Branches を絞る)");
							break;
						}
						if (d.ReadPhaseOf(product) < producer->declaration.ProducePhaseOf(product))
						{
							fail(entry, u8"成果 '" + ToU8(product) + u8"' を生成相(BuildGraph)より前の相(PrepareView)で読もうとしています(producer '"
								+ ToU8(producer->declaration.id) + u8"' は BuildGraph で生成)");
							break;
						}
					}
					if (!entry.enabled)
					{
						break;
					}
					for (const StringId product : d.optional)
					{
						if (const Entry* const producer{ producerIn(product, branch) };
							producer != nullptr && d.ReadPhaseOf(product) < producer->declaration.ProducePhaseOf(product))
						{
							fail(entry, u8"任意成果 '" + ToU8(product) + u8"' を生成相(BuildGraph)より前の相(PrepareView)で読もうとしています(producer '"
								+ ToU8(producer->declaration.id) + u8"')");
							break;
						}
					}
					if (!entry.enabled)
					{
						break;
					}
					for (const StringId product : d.modifies)
					{
						if (producerIn(product, branch) == nullptr)
						{
							fail(entry, u8"差し替え対象の成果 '" + ToU8(product) + u8"' の producer が分岐 " + RenderBranchName(branch)
								+ u8" にありません(任意なら ModifiesIfPresent)");
							break;
						}
					}
				}
				for (const StringId capability : d.requiresCapabilities)
				{
					if (!entry.enabled)
					{
						break;
					}
					const auto it{ providerOf.find(capability.GetValue()) };
					if (it == providerOf.end() || it->second.empty() || !entries[it->second.front()].enabled)
					{
						fail(entry, u8"能力 '" + ToU8(capability) + u8"' の provider がありません(差し替えたノードは同じ能力を ProvidesCapability すること)");
					}
				}
			}

			// 4c) 依存辺(同じ分岐を走るノード間にだけ張る)。位相逆走は宣言側を外す。
			edges.clear();
			const auto addEdge = [&](const size_t before, const size_t after, const size_t declaredBy)
			{
				if (before == after || !entries[before].enabled || !entries[after].enabled
					|| !Overlaps(entries[before].declaration.branches, entries[after].declaration.branches))
				{
					return;
				}
				edges.push_back(Edge{ before, after, declaredBy });
			};
			for (size_t i{ 0 }; i < n; ++i)
			{
				const RenderPipelineNodeDeclaration& d{ entries[i].declaration };
				if (!entries[i].enabled)
				{
					continue;
				}
				for (const std::vector<StringId>* list : { &d.required, &d.optional, &d.modifies, &d.modifiesIfPresent })
				{
					for (const StringId product : *list)
					{
						if (const auto it{ producerOf.find(product.GetValue()) }; it != producerOf.end())
						{
							for (const size_t producer : it->second)
							{
								addEdge(producer, i, i);
							}
						}
						// 差し替え(Modifies)→ 読み手: 位相キーが前の modifier は、この読み手より前に走ることを**辺**で固定する
						// (優先度の並びだけに任せない)。読み手が「差し替え前」を読みたいなら位相キーを modifier より前に置く。
						// 同じ位相キーは 4d で曖昧(エラー)。modifier 同士の辺にもなる(差し替えの連鎖の順序)。
						if (const auto it{ modifierOf.find(product.GetValue()) }; it != modifierOf.end())
						{
							for (const size_t modifier : it->second)
							{
								if (modifier != i && OrderLess(entries[modifier].declaration, d))
								{
									addEdge(modifier, i, i);
								}
							}
						}
					}
				}
				for (const StringId capability : d.requiresCapabilities)
				{
					if (const auto it{ providerOf.find(capability.GetValue()) }; it != providerOf.end())
					{
						for (const size_t provider : it->second)
						{
							addEdge(provider, i, i);
						}
					}
				}
				for (const StringId other : d.after)
				{
					if (const auto it{ byId.find(other.GetValue()) }; it != byId.end())
					{
						addEdge(it->second, i, i);
					}
				}
				for (const StringId other : d.before)
				{
					if (const auto it{ byId.find(other.GetValue()) }; it != byId.end())
					{
						addEdge(i, it->second, i);
					}
				}
			}
			for (const Edge& edge : edges)
			{
				if (entries[edge.before].enabled && entries[edge.after].enabled
					&& entries[edge.before].declaration.phase > entries[edge.after].declaration.phase)
				{
					fail(entries[edge.declaredBy], u8"位相を逆走する依存です('" + ToU8(entries[edge.before].declaration.id)
						+ u8"' → '" + ToU8(entries[edge.after].declaration.id) + u8"' の順が要るが、宣言した位相がそれと矛盾)");
				}
			}

			// 4d) 分岐ごとのトポロジカルソート(Kahn)。候補が複数なら位相+優先度 → Recipe 順。循環は外す。
			//     同じ成果を差し替える(Modifies/ModifiesIfPresent)ノード同士が同じ位相キーで順序辺を持たない = 曖昧(エラー)。
			for (uint8_t b{ 0 }; b < kRenderBranchCount; ++b)
			{
				const RenderBranch branch{ static_cast<RenderBranch>(b) };
				std::vector<std::vector<size_t>> successors(n);
				std::vector<uint32_t> indegree(n, 0);
				const auto inBranch = [&](const size_t i)
				{
					return entries[i].enabled && Includes(entries[i].declaration.branches, branch);
				};
				// この分岐の曖昧判定が何かを外したら、辺を張り直すために収束ループへ戻る(外したノードの辺を残したまま
				// ソートすると、そのノードを含む循環に巻き込まれた残存ノードまで循環として外れる)。
				const size_t errorsBeforeBranch{ plan->errors.size() };
				for (const Edge& edge : edges)
				{
					if (inBranch(edge.before) && inBranch(edge.after))
					{
						successors[edge.before].push_back(edge.after);
						++indegree[edge.after];
					}
				}
				// 曖昧な modifier: 同じ成果・同じ位相キー・到達関係なし。後着(Recipe 順)を外す。
				std::unordered_map<uint32_t, std::vector<size_t>> modifiersOf{};
				for (size_t i{ 0 }; i < n; ++i)
				{
					if (!inBranch(i))
					{
						continue;
					}
					for (const std::vector<StringId>* list : { &entries[i].declaration.modifies, &entries[i].declaration.modifiesIfPresent })
					{
						for (const StringId product : *list)
						{
							std::vector<size_t>& list2{ modifiersOf[product.GetValue()] };
							for (const size_t other : list2)
							{
								if (!entries[other].enabled || !SameOrderKey(entries[other].declaration, entries[i].declaration))
								{
									continue;
								}
								if (!Reaches(successors, other, i) && !Reaches(successors, i, other))
								{
									fail(entries[i], u8"成果 '" + ToU8(product) + u8"' を差し替える順序が '" + ToU8(entries[other].declaration.id)
										+ u8"' と曖昧です(同じ位相キーで After/Before の関係が無い。順序を明示する)");
									break;
								}
							}
							if (!entries[i].enabled)
							{
								break;
							}
							list2.push_back(i);
						}
						if (!entries[i].enabled)
						{
							break;
						}
					}
				}
				// 曖昧な読み手: 差し替える(Modifies)ノードと同じ位相キーで成果を読み、到達関係が無い = 差し替え前後のどちらを
				// 読むか優先度では決まらない。後着(Recipe 順)を外す(読み手でも modifier でも)。
				for (size_t i{ 0 }; i < n; ++i)
				{
					if (!inBranch(i))
					{
						continue;
					}
					for (const std::vector<StringId>* list : { &entries[i].declaration.required, &entries[i].declaration.optional })
					{
						for (const StringId product : *list)
						{
							const auto it{ modifierOf.find(product.GetValue()) };
							if (it == modifierOf.end())
							{
								continue;
							}
							for (const size_t modifier : it->second)
							{
								if (modifier == i || !inBranch(modifier) || !SameOrderKey(entries[modifier].declaration, entries[i].declaration))
								{
									continue;
								}
								if (!Reaches(successors, modifier, i) && !Reaches(successors, i, modifier))
								{
									const size_t later{ entries[i].recipeIndex > entries[modifier].recipeIndex ? i : modifier };
									fail(entries[later], u8"成果 '" + ToU8(product) + u8"' を読む '" + ToU8(entries[i].declaration.id)
										+ u8"' と差し替える '" + ToU8(entries[modifier].declaration.id)
										+ u8"' の順序が曖昧です(同じ位相キーで After/Before の関係が無い。順序を明示する)");
									break;
								}
							}
							if (!entries[i].enabled)
							{
								break;
							}
						}
						if (!entries[i].enabled)
						{
							break;
						}
					}
				}
				if (plan->errors.size() != errorsBeforeBranch)
				{
					break; // 外したノードの辺が successors/indegree に残っている。4a から張り直す(changed = true)
				}
				std::vector<size_t> ready{};
				for (size_t i{ 0 }; i < n; ++i)
				{
					if (inBranch(i) && indegree[i] == 0)
					{
						ready.push_back(i);
					}
				}
				std::vector<uint32_t>& sorted{ plan->_branchOrder[b] };
				sorted.clear();
				while (!ready.empty())
				{
					const auto best{ std::min_element(ready.begin(), ready.end(), better) };
					const size_t i{ *best };
					ready.erase(best);
					sorted.push_back(static_cast<uint32_t>(i));
					for (const size_t s : successors[i])
					{
						if (--indegree[s] == 0)
						{
							ready.push_back(s);
						}
					}
				}
				for (size_t i{ 0 }; i < n; ++i)
				{
					if (inBranch(i) && std::find(sorted.begin(), sorted.end(), static_cast<uint32_t>(i)) == sorted.end())
					{
						fail(entries[i], std::u8string{ u8"依存が循環しています(分岐 " } + RenderBranchName(branch)
							+ u8"。After/Before/Requires の宣言を見直す)");
					}
				}
			}

			changed = plan->errors.size() != errorsBefore; // 何かを外した = 依存先が消えた可能性があるので再検証
		}

		// ---- 5) 全分岐の和の実行順(診断/FindNode 用)。辺は分岐内で非循環だが和では稀に循環し得るので残りは既定順で末尾へ ----
		std::vector<size_t> unionOrder{};
		{
			std::vector<std::vector<size_t>> successors(n);
			std::vector<uint32_t> indegree(n, 0);
			for (const Edge& edge : edges)
			{
				if (entries[edge.before].enabled && entries[edge.after].enabled)
				{
					successors[edge.before].push_back(edge.after);
					++indegree[edge.after];
				}
			}
			std::vector<size_t> ready{};
			for (size_t i{ 0 }; i < n; ++i)
			{
				if (entries[i].enabled && indegree[i] == 0)
				{
					ready.push_back(i);
				}
			}
			while (!ready.empty())
			{
				const auto best{ std::min_element(ready.begin(), ready.end(), better) };
				const size_t i{ *best };
				ready.erase(best);
				unionOrder.push_back(i);
				for (const size_t s : successors[i])
				{
					if (--indegree[s] == 0)
					{
						ready.push_back(s);
					}
				}
			}
			std::vector<size_t> rest{};
			for (size_t i{ 0 }; i < n; ++i)
			{
				if (entries[i].enabled && std::find(unionOrder.begin(), unionOrder.end(), i) == unionOrder.end())
				{
					rest.push_back(i);
				}
			}
			std::sort(rest.begin(), rest.end(), better);
			unionOrder.insert(unionOrder.end(), rest.begin(), rest.end());
		}

		// ---- 6) 成果配置を確定し、entries を実行順に並べ替える(無効は末尾へ)。分岐列は新 index へ写す ----
		std::vector<uint32_t> newIndex(n, 0);
		std::vector<Entry> ordered{};
		ordered.reserve(n);
		for (const size_t i : unionOrder)
		{
			const Entry& entry{ entries[i] };
			for (const RenderPipelineProductTypeInfo& info : entry.declaration.productTypes)
			{
				(void)plan->layout.Add(info); // 矛盾は 3) で外している
			}
			for (const StringId product : entry.declaration.produces)
			{
				(void)plan->layout.SetPhase(product, entry.declaration.ProducePhaseOf(product)); // 矛盾は 4a) で外している
			}
			newIndex[i] = static_cast<uint32_t>(ordered.size());
			ordered.push_back(std::move(entries[i]));
		}
		for (size_t i{ 0 }; i < n; ++i)
		{
			if (!entries[i].enabled && entries[i].declaration.id.IsValid())
			{
				newIndex[i] = static_cast<uint32_t>(ordered.size());
				ordered.push_back(std::move(entries[i]));
			}
		}
		for (uint8_t b{ 0 }; b < kRenderBranchCount; ++b)
		{
			for (uint32_t& index : plan->_branchOrder[b])
			{
				index = newIndex[index];
			}
		}
		entries = std::move(ordered);
		return plan;
	}

	void RenderPipelinePlan::Bind(const Span<IRenderPipelineNode* const> enabledNodesInEntryOrder)
	{
		order.clear();
		capabilityProviders.clear();
		for (auto& list : branches)
		{
			list.clear();
		}
		size_t next{ 0 };
		for (Entry& entry : entries)
		{
			if (!entry.enabled)
			{
				entry.node = nullptr;
				continue;
			}
			ZEN_CHECK(next < enabledNodesInEntryOrder.size());
			entry.node = enabledNodesInEntryOrder[next++];
			ZEN_CHECK(entry.node != nullptr);
			order.push_back(entry.node);
			for (const StringId capability : entry.declaration.providesCapabilities)
			{
				capabilityProviders.emplace(capability.GetValue(), entry.node);
			}
		}
		ZEN_CHECK(next == enabledNodesInEntryOrder.size());
		for (uint8_t b{ 0 }; b < kRenderBranchCount; ++b)
		{
			for (const uint32_t index : _branchOrder[b])
			{
				if (entries[index].enabled)
				{
					branches[b].push_back(entries[index].node);
				}
			}
		}
	}
}
