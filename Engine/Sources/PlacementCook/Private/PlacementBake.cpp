#include <ZnPlacementCook/PlacementBake.h>
#include <ZnPlacementCook/PlacementGeometry.h>
#include <ZnPlacementCook/PlacementHash.h>
#include <ZnPlacementCook/PlacementViability.h>
#include <algorithm>
#include <cstdint>
#include <unordered_set>
#include <vector>

// 決定経路: 整数/固定小数のみ(float/double 禁止 = PlacementLintTest)。セクタ内は単一スレッド逐次。

namespace zen
{
	namespace
	{
		/** 解決中の候補。 */
		struct Candidate final
		{
			uint64_t cellId{ 0 };   // attempt 0 の ID(セル同一性・密度判定)
			uint32_t layerIndex{ 0 };
			uint32_t cellIndex{ 0 };
			uint16_t viability{ 0 };
			int32_t priority{ 0 };
			Fixed x{ 0 }, z{ 0 };   // attempt 0 の位置
			Fixed biomeWeight{ kFixedOne };
		};

		/** 採用済み個体(コライダ付き)。 */
		struct Placed final
		{
			PlacedInstanceResult instance{};
			PlacementCollider collider{};
			uint16_t exclusionGroup{ 0 };
			bool removed{ false };
		};

		struct SectorContext final
		{
			const PlacementBakeInput* input{ nullptr };
			int32_t sx{ 0 };
			int32_t sz{ 0 };
			uint32_t originSector{ 0 };
			bool phaseA{ true };
			std::vector<PlacementCollider> fixedColliders{}; // 隣セクタの相 A(はみ出し・接触)+ 台帳固定
			std::unordered_set<uint64_t> excluded{};
			std::vector<Placed> placed{};
		};

		[[nodiscard]] bool IsRootLayer(Span<const PlacementLayerDesc> layers, const uint32_t index) noexcept
		{
			for (const PlacementLayerDesc& l : layers)
			{
				for (const uint32_t c : l.children)
				{
					if (c == index)
					{
						return false;
					}
				}
			}
			return true;
		}

		/** セルの格子: セクタあたり 2^k セル。 */
		[[nodiscard]] uint32_t CellsPerAxis(const PlacementLayerDesc& layer) noexcept
		{
			const uint32_t k{ layer.footprintLog2 > kPlacementMaxFootprintLog2 ? kPlacementMaxFootprintLog2 : layer.footprintLog2 };
			return 1u << k;
		}

		/** 密度 → セル採用確率(Q16.16。本/100m² × セル面積/100)。 */
		[[nodiscard]] Fixed CellAcceptProbability(const PlacementLayerDesc& layer) noexcept
		{
			const uint32_t cells{ CellsPerAxis(layer) };
			// セル辺 = 128 / cells m。面積 = 16384 / cells² m²。p = density × 面積 / 100。
			const int64_t areaTimes100{ (static_cast<int64_t>(kPlacementSectorMeters) * kPlacementSectorMeters * kFixedOne) / (static_cast<int64_t>(cells) * cells) }; // Q16.16 m²
			const int64_t p{ (static_cast<int64_t>(layer.density) * areaTimes100) / (100 * static_cast<int64_t>(kFixedOne)) };
			return p > kFixedOne ? kFixedOne : static_cast<Fixed>(p);
		}

		[[nodiscard]] uint32_t ChooseSpecies(const PlacementLayerDesc& layer, const uint64_t id) noexcept
		{
			if (layer.species.size() <= 1)
			{
				return 0;
			}
			int64_t total{ 0 };
			for (const PlacementSpeciesDesc& s : layer.species)
			{
				total += s.weight > 0 ? s.weight : 0;
			}
			if (total <= 0)
			{
				return 0;
			}
			const int64_t pick{ (static_cast<int64_t>(PlacementRandomFixed01(id, 4)) * total) >> kFixedShift };
			int64_t acc{ 0 };
			for (uint32_t i = 0; i < layer.species.size(); ++i)
			{
				acc += layer.species[i].weight > 0 ? layer.species[i].weight : 0;
				if (pick < acc)
				{
					return i;
				}
			}
			return static_cast<uint32_t>(layer.species.size() - 1);
		}

		/** 候補 (cell, attempt) の位置(セル内ジッタ)。 */
		void CellPosition(const SectorContext& ctx, const PlacementLayerDesc& layer, const uint32_t cellIndex, const uint64_t id, Fixed& outX, Fixed& outZ) noexcept
		{
			const uint32_t cells{ CellsPerAxis(layer) };
			const uint32_t cx{ cellIndex % cells }, cz{ cellIndex / cells };
			const Fixed cellSize{ kPlacementSectorFixed / static_cast<int32_t>(cells) };
			const Fixed jx{ FixedMul(cellSize, PlacementRandomFixed01(id, 1)) };
			const Fixed jz{ FixedMul(cellSize, PlacementRandomFixed01(id, 2)) };
			outX = FixedFromInt(ctx.sx * kPlacementSectorMeters) + static_cast<Fixed>(cx) * cellSize + jx;
			outZ = FixedFromInt(ctx.sz * kPlacementSectorMeters) + static_cast<Fixed>(cz) * cellSize + jz;
		}

		[[nodiscard]] bool CellExcluded(const SectorContext& ctx, const PlacementLayerDesc& layer, const uint32_t cellIndex, const uint64_t parentId) noexcept
		{
			if (ctx.excluded.empty())
			{
				return false;
			}
			const uint32_t attempts{ layer.rules.attempts == 0 ? 1u : (layer.rules.attempts > kPlacementMaxAttempts ? kPlacementMaxAttempts : layer.rules.attempts) };
			for (uint32_t a = 0; a < attempts; ++a)
			{
				if (ctx.excluded.count(MakePlacementCandidateId(layer.layerGuid, layer.latticeVersion, ctx.originSector, cellIndex, a, parentId)) != 0)
				{
					return true;
				}
			}
			return false;
		}

		[[nodiscard]] bool BiomeAllows(const PlacementBakeInput& input, const PlacementLayerDesc& layer, const Fixed x, const Fixed z, Fixed& outWeight) noexcept
		{
			outWeight = kFixedOne;
			if (input.worldData == nullptr)
			{
				return true;
			}
			if (layer.biomeId != 0xFF && layer.biomeLayer < kPlacementWorldDataLayerCount)
			{
				// バイオーム指定あり: 格納層(既定 BiomeId / 表が指す Id 属性)の最近傍テクセルが一致する場所だけ(ID は補間しない)。
				// 層が無い = 値 0(どのバイオームでもない)= 置かない(「まだ塗っていないので全域に生える」を作らない)。
				const PlacementWorldDataLayer idKind{ static_cast<PlacementWorldDataLayer>(layer.biomeLayer) };
				const PlacementWorldDataLayerView& idLayer{ input.worldData->layers[layer.biomeLayer] };
				if (idLayer.data == nullptr || idLayer.texelsPerSector == 0)
				{
					return false;
				}
				const Fixed texelM{ FixedDiv(kPlacementSectorFixed, FixedFromInt(static_cast<int32_t>(idLayer.texelsPerSector))) };
				uint32_t id{ 0 };
				if (!PlacementLoadTexel(*input.worldData, idKind, FixedRound(FixedDiv(x, texelM)), FixedRound(FixedDiv(z, texelM)), id) || id != layer.biomeId)
				{
					return false;
				}
			}
			Fixed w{ kFixedOne };
			if (PlacementSampleWorldData(*input.worldData, PlacementWorldDataLayer::BiomeWeight, x, z, w))
			{
				outWeight = w;
			}
			return true;
		}

		[[nodiscard]] bool Overlaps(const SectorContext& ctx, const PlacementCollider& c, const uint16_t group) noexcept
		{
			for (const PlacementCollider& f : ctx.fixedColliders)
			{
				if (PlacementCollidersOverlap(c, f))
				{
					return true;
				}
			}
			for (const Placed& p : ctx.placed)
			{
				if (p.removed)
				{
					continue;
				}
				if (group != 0 && p.exclusionGroup != 0 && p.exclusionGroup != group)
				{
					continue; // 別グループ同士は重なってよい
				}
				if (PlacementCollidersOverlap(c, p.collider))
				{
					return true;
				}
			}
			return false;
		}

		/**
		* 候補を 1 個体として置く(attempts 回の再試行)。成功で placed に追加し index を返す。
		* parent != nullptr = 子(位置は親からの相対)。
		*/
		[[nodiscard]] bool TryPlace(SectorContext& ctx, const PlacementLayerDesc& layer, const uint32_t layerIndex,
			const uint32_t cellIndex, const uint64_t parentId, const Placed* parent, const Fixed childOffsetMax, const uint8_t depth, uint32_t& outIndex)
		{
			const PlacementBakeInput& input{ *ctx.input };
			const uint32_t attempts{ layer.rules.attempts == 0 ? 1u : (layer.rules.attempts > kPlacementMaxAttempts ? kPlacementMaxAttempts : layer.rules.attempts) };
			for (uint32_t attempt = 0; attempt < attempts; ++attempt)
			{
				const uint64_t id{ MakePlacementCandidateId(layer.layerGuid, layer.latticeVersion, ctx.originSector, cellIndex, attempt, parentId) };
				Fixed x{ 0 }, z{ 0 };
				Fixed parentDistance{ 0 };
				if (parent == nullptr)
				{
					CellPosition(ctx, layer, cellIndex, id, x, z);
				}
				else
				{
					// 親からの相対(親レイヤーの childOffsetMax): 半径 = √u × max(面積一様)、角 = 2π v。
					const Fixed r{ FixedMul(FixedSqrt(PlacementRandomFixed01(id, 1)), childOffsetMax) };
					const Fixed angle{ FixedMul(PlacementRandomFixed01(id, 2), kFixedTwoPi) };
					x = parent->instance.x + FixedMul(r, FixedCos(angle));
					z = parent->instance.z + FixedMul(r, FixedSin(angle));
					parentDistance = r;
				}
				Fixed biomeWeight{ kFixedOne };
				if (!BiomeAllows(input, layer, x, z, biomeWeight))
				{
					continue;
				}
				PlacementViabilityContext vctx{};
				vctx.worldData = input.worldData;
				vctx.x = x;
				vctx.z = z;
				vctx.parentDistance = parentDistance;
				vctx.biomeWeight = biomeWeight;
				vctx.noiseSeed = input.seed;
				const uint16_t viability{ EvaluatePlacementViability(layer.viability, vctx) };
				if (viability == 0)
				{
					continue;
				}
				// 接地
				Fixed y{ 0 };
				FixedVec3 normal{};
				if (input.worldData != nullptr && PlacementSampleHeight(*input.worldData, x, z, y))
				{
					normal = PlacementSampleNormal(*input.worldData, x, z);
					if (layer.rules.slopeLimitTan > 0 && PlacementNormalSlopeTan(normal) > layer.rules.slopeLimitTan)
					{
						continue;
					}
				}
				y -= layer.rules.sink;
				// 種・スケール
				const uint32_t speciesIndex{ ChooseSpecies(layer, id) };
				if (speciesIndex >= layer.species.size())
				{
					return false;
				}
				const PlacementSpeciesDesc& species{ layer.species[speciesIndex] };
				const Fixed viabilityFixed{ FixedFromU16Norm(viability) };
				Fixed scale{ PlacementRandomFixedRange(id, 5, layer.rules.scaleMin, layer.rules.scaleMax) };
				scale = FixedMul(scale, FixedLerp(species.sizeByViabilityMin, species.sizeByViabilityMax, viabilityFixed));
				if (scale <= 0)
				{
					scale = 1;
				}
				const PlacementCollider collider{ MakePlacementCollider(species, x, y, z, scale) };
				// はみ出し規則(§6.1)
				if (ctx.phaseA)
				{
					if (PlacementColliderProtrudes(collider, ctx.sx, ctx.sz, layer.rules.maxProtrusion))
					{
						continue;
					}
				}
				else if (PlacementColliderProtrudes(collider, ctx.sx, ctx.sz, 0))
				{
					continue;
				}
				if (Overlaps(ctx, collider, layer.exclusionGroup))
				{
					continue;
				}
				// 回転
				Fixed yaw{ 0 };
				switch (layer.rules.yaw)
				{
				case PlacementYawMode::Slope:
					yaw = FixedAtan2(-normal.z, -normal.x); // 下り方向
					break;
				case PlacementYawMode::Wind:
				case PlacementYawMode::Random:
				default:
					yaw = FixedMul(PlacementRandomFixed01(id, 6), kFixedTwoPi);
					break;
				}
				Placed p{};
				p.instance.candidateId = id;
				p.instance.parentId = parentId;
				p.instance.layerIndex = layerIndex;
				p.instance.speciesIndex = speciesIndex;
				p.instance.x = x;
				p.instance.y = y;
				p.instance.z = z;
				p.instance.scale = scale;
				p.instance.rotation = PlacementComputeRotation(layer.rules, normal, yaw);
				p.instance.viability = viability;
				p.instance.seed = static_cast<uint16_t>(PlacementRandomU32(id, 7) & 0xFFFFu);
				p.instance.depth = depth;
				uint8_t flags{ 0 };
				if (layer.essential)
				{
					flags |= kPlacedFlagEssential;
				}
				else
				{
					flags |= static_cast<uint8_t>(layer.budget.qualityTier & kPlacedFlagQualityMask);
				}
				if (ctx.phaseA && PlacementColliderProtrudes(collider, ctx.sx, ctx.sz, 0))
				{
					flags |= kPlacedFlagProtruding;
				}
				if (layer.rules.collision == PlacementCollision::Static)
				{
					flags |= kPlacedFlagCollision;
				}
				p.instance.flags = flags;
				p.collider = collider;
				p.exclusionGroup = layer.exclusionGroup;
				outIndex = static_cast<uint32_t>(ctx.placed.size());
				ctx.placed.push_back(p);
				return true;
			}
			return false;
		}

		/** 子レイヤー(§6.3 手順 4)。 */
		void PlaceChildren(SectorContext& ctx, const uint32_t parentIndex, const uint8_t depth)
		{
			if (depth >= kPlacementMaxChildDepth)
			{
				return;
			}
			const PlacementBakeInput& input{ *ctx.input };
			const uint32_t parentLayerIndex{ ctx.placed[parentIndex].instance.layerIndex };
			if (parentLayerIndex >= input.layers.size())
			{
				return;
			}
			const PlacementLayerDesc& parentLayer{ input.layers[parentLayerIndex] };
			const uint64_t parentId{ ctx.placed[parentIndex].instance.candidateId };
			for (const uint32_t childLayerIndex : parentLayer.children)
			{
				if (childLayerIndex >= input.layers.size() || childLayerIndex == parentLayerIndex)
				{
					continue;
				}
				const PlacementLayerDesc& childLayer{ input.layers[childLayerIndex] };
				if (childLayer.tier != PlacementTier::Baked || childLayer.species.empty())
				{
					continue;
				}
				const uint32_t count{ parentLayer.childCount };
				// 子の密度 = 親 1 個あたりの期待本数(density)。採用確率 = density / count。
				const Fixed p{ count == 0 ? 0 : FixedMin(kFixedOne, FixedDiv(childLayer.density, FixedFromInt(static_cast<int32_t>(count)))) };
				for (uint32_t i = 0; i < count; ++i)
				{
					if (CellExcluded(ctx, childLayer, i, parentId))
					{
						continue;
					}
					const uint64_t id0{ MakePlacementCandidateId(childLayer.layerGuid, childLayer.latticeVersion, ctx.originSector, i, 0, parentId) };
					if (PlacementRandomFixed01(id0, 3) >= p)
					{
						continue;
					}
					uint32_t childIndex{ 0 };
					const Placed parentCopy{ ctx.placed[parentIndex] }; // placed の再確保に備えてコピー
					if (TryPlace(ctx, childLayer, childLayerIndex, i, parentId, &parentCopy, parentLayer.childOffsetMax, static_cast<uint8_t>(depth + 1), childIndex))
					{
						PlaceChildren(ctx, childIndex, static_cast<uint8_t>(depth + 1));
					}
				}
			}
		}

		/** 部分木を除去(予算・§6.3 手順 5)。 */
		void RemoveSubtree(SectorContext& ctx, const uint32_t index)
		{
			ctx.placed[index].removed = true;
			const uint64_t id{ ctx.placed[index].instance.candidateId };
			for (uint32_t i = 0; i < ctx.placed.size(); ++i)
			{
				if (!ctx.placed[i].removed && ctx.placed[i].instance.parentId == id)
				{
					RemoveSubtree(ctx, i);
				}
			}
		}

		void ApplyBudget(SectorContext& ctx)
		{
			const PlacementBakeInput& input{ *ctx.input };
			for (uint32_t layerIndex = 0; layerIndex < input.layers.size(); ++layerIndex)
			{
				const PlacementLayerDesc& layer{ input.layers[layerIndex] };
				if (layer.budget.maxPerSector == 0xFFFFFFFFu)
				{
					continue;
				}
				// 根個体(固定は数えるが落とさない)
				std::vector<uint32_t> roots{};
				uint32_t pinnedCount{ 0 };
				for (uint32_t i = 0; i < ctx.placed.size(); ++i)
				{
					const Placed& p{ ctx.placed[i] };
					if (p.removed || p.instance.layerIndex != layerIndex || p.instance.depth != 0)
					{
						continue;
					}
					if (p.instance.flags & kPlacedFlagPinned)
					{
						++pinnedCount;
					}
					else
					{
						roots.push_back(i);
					}
				}
				const uint32_t total{ pinnedCount + static_cast<uint32_t>(roots.size()) };
				if (total <= layer.budget.maxPerSector)
				{
					continue;
				}
				uint32_t drop{ total - layer.budget.maxPerSector };
				std::sort(roots.begin(), roots.end(), [&ctx](const uint32_t a, const uint32_t b) {
					const PlacedInstanceResult& ia{ ctx.placed[a].instance };
					const PlacedInstanceResult& ib{ ctx.placed[b].instance };
					if (ia.viability != ib.viability)
					{
						return ia.viability < ib.viability;
					}
					return ia.candidateId < ib.candidateId;
				});
				for (const uint32_t r : roots)
				{
					if (drop == 0)
					{
						break;
					}
					RemoveSubtree(ctx, r);
					--drop;
				}
			}
		}

		/** 台帳(§6.3 手順 1)。 */
		void RegisterOverrides(SectorContext& ctx)
		{
			const PlacementBakeInput& input{ *ctx.input };
			for (const PlacementOverride& o : input.overrides)
			{
				if (o.op == PlacementOverrideOp::Delete || o.op == PlacementOverrideOp::Move)
				{
					ctx.excluded.insert(o.candidateId);
				}
				if ((o.op == PlacementOverrideOp::Move || o.op == PlacementOverrideOp::Pin)
					&& o.currentSectorX == ctx.sx && o.currentSectorZ == ctx.sz && o.layerIndex < input.layers.size())
				{
					const PlacementLayerDesc& layer{ input.layers[o.layerIndex] };
					if (o.speciesIndex >= layer.species.size())
					{
						continue;
					}
					Placed p{};
					p.instance.candidateId = o.candidateId;
					p.instance.parentId = 0;
					p.instance.layerIndex = o.layerIndex;
					p.instance.speciesIndex = o.speciesIndex;
					p.instance.x = o.x;
					p.instance.y = o.y;
					p.instance.z = o.z;
					p.instance.scale = o.scale;
					p.instance.rotation = o.rotation;
					p.instance.viability = 65535;
					p.instance.seed = o.seed;
					p.instance.depth = 0;
					uint8_t flags{ kPlacedFlagPinned };
					if (layer.essential)
					{
						flags |= kPlacedFlagEssential;
					}
					if (layer.rules.collision == PlacementCollision::Static)
					{
						flags |= kPlacedFlagCollision;
					}
					p.instance.flags = flags;
					p.collider = MakePlacementCollider(layer.species[o.speciesIndex], o.x, o.y, o.z, o.scale);
					p.exclusionGroup = layer.exclusionGroup;
					ctx.placed.push_back(p);
				}
			}
			// 固定個体の並びを決定的に(台帳の順序に依存しない)。
			std::sort(ctx.placed.begin(), ctx.placed.end(), [](const Placed& a, const Placed& b) {
				return a.instance.candidateId < b.instance.candidateId;
			});
		}

		void SolveSector(const PlacementBakeInput& input, const int32_t sx, const int32_t sz, const uint32_t sectorsX,
			Span<const PlacementCollider> neighbourColliders, PlacedSectorResult& out)
		{
			SectorContext ctx{};
			ctx.input = &input;
			ctx.sx = sx;
			ctx.sz = sz;
			ctx.originSector = static_cast<uint32_t>(sz) * sectorsX + static_cast<uint32_t>(sx);
			ctx.phaseA = IsPlacementSectorPhaseA(sx, sz);
			ctx.fixedColliders.assign(neighbourColliders.begin(), neighbourColliders.end());
			RegisterOverrides(ctx);
			// 固定個体の子(Move した親の子は新位置から再生成)。
			const uint32_t pinnedCount{ static_cast<uint32_t>(ctx.placed.size()) };
			for (uint32_t i = 0; i < pinnedCount; ++i)
			{
				PlaceChildren(ctx, i, 0);
			}
			// (2) Density: 全根レイヤーの候補
			std::vector<Candidate> candidates{};
			for (uint32_t layerIndex = 0; layerIndex < input.layers.size(); ++layerIndex)
			{
				const PlacementLayerDesc& layer{ input.layers[layerIndex] };
				if (layer.tier != PlacementTier::Baked || layer.species.empty() || !IsRootLayer(input.layers, layerIndex))
				{
					continue;
				}
				const uint32_t cells{ CellsPerAxis(layer) };
				const Fixed p{ CellAcceptProbability(layer) };
				for (uint32_t cellIndex = 0; cellIndex < cells * cells; ++cellIndex)
				{
					if (CellExcluded(ctx, layer, cellIndex, 0))
					{
						continue;
					}
					const uint64_t id0{ MakePlacementCandidateId(layer.layerGuid, layer.latticeVersion, ctx.originSector, cellIndex, 0, 0) };
					if (PlacementRandomFixed01(id0, 3) >= p)
					{
						continue;
					}
					Candidate c{};
					c.cellId = id0;
					c.layerIndex = layerIndex;
					c.cellIndex = cellIndex;
					c.priority = layer.priority;
					CellPosition(ctx, layer, cellIndex, id0, c.x, c.z);
					if (!BiomeAllows(input, layer, c.x, c.z, c.biomeWeight))
					{
						continue;
					}
					PlacementViabilityContext vctx{};
					vctx.worldData = input.worldData;
					vctx.x = c.x;
					vctx.z = c.z;
					vctx.biomeWeight = c.biomeWeight;
					vctx.noiseSeed = input.seed;
					c.viability = EvaluatePlacementViability(layer.viability, vctx);
					if (c.viability == 0)
					{
						continue;
					}
					candidates.push_back(c);
				}
			}
			// (3) 順位 = (priority 降順, viability 降順, id 昇順)の全順序
			std::sort(candidates.begin(), candidates.end(), [](const Candidate& a, const Candidate& b) {
				if (a.priority != b.priority)
				{
					return a.priority > b.priority;
				}
				if (a.viability != b.viability)
				{
					return a.viability > b.viability;
				}
				return a.cellId < b.cellId;
			});
			for (const Candidate& c : candidates)
			{
				uint32_t index{ 0 };
				if (TryPlace(ctx, input.layers[c.layerIndex], c.layerIndex, c.cellIndex, 0, nullptr, 0, 0, index))
				{
					PlaceChildren(ctx, index, 0);
				}
			}
			// (5) 予算
			ApplyBudget(ctx);
			// 出力(決定的順序)
			out.sectorX = sx;
			out.sectorZ = sz;
			out.instances.clear();
			for (const Placed& p : ctx.placed)
			{
				if (!p.removed)
				{
					out.instances.push_back(p.instance);
				}
			}
			std::sort(out.instances.begin(), out.instances.end(), [](const PlacedInstanceResult& a, const PlacedInstanceResult& b) {
				if (a.layerIndex != b.layerIndex)
				{
					return a.layerIndex < b.layerIndex;
				}
				return a.candidateId < b.candidateId;
			});
			out.inputHash = HashPlacementSectorInput(input, sx, sz);
		}

		/** 相 B の入力: 8 近傍の相 A 個体のうち、このセクタに触れるもの。 */
		void CollectNeighbourColliders(const PlacementBakeInput& input, const PlacementBakeResult& result, const int32_t sx, const int32_t sz,
			std::vector<PlacementCollider>& out)
		{
			out.clear();
			for (int32_t dz = -1; dz <= 1; ++dz)
			{
				for (int32_t dx = -1; dx <= 1; ++dx)
				{
					if (dx == 0 && dz == 0)
					{
						continue;
					}
					const PlacedSectorResult* n{ result.Sector(sx + dx, sz + dz) };
					if (n == nullptr || !IsPlacementSectorPhaseA(sx + dx, sz + dz))
					{
						continue;
					}
					for (const PlacedInstanceResult& inst : n->instances)
					{
						if (inst.layerIndex >= input.layers.size() || inst.speciesIndex >= input.layers[inst.layerIndex].species.size())
						{
							continue;
						}
						const PlacementCollider c{ MakePlacementCollider(input.layers[inst.layerIndex].species[inst.speciesIndex], inst.x, inst.y, inst.z, inst.scale) };
						if (PlacementColliderTouchesSector(c, sx, sz))
						{
							out.push_back(c);
						}
					}
				}
			}
			// 入力順を決定的に(近傍の走査順は固定だが念のため ID ではなく座標で安定化)。
			std::sort(out.begin(), out.end(), [](const PlacementCollider& a, const PlacementCollider& b) {
				if (a.x != b.x) return a.x < b.x;
				if (a.z != b.z) return a.z < b.z;
				if (a.radius != b.radius) return a.radius < b.radius;
				return a.yMin < b.yMin;
			});
		}

		[[nodiscard]] uint64_t HashLayer(const PlacementLayerDesc& l) noexcept
		{
			uint64_t h{ PlacementHashCombine(l.layerGuid.low, l.layerGuid.high) };
			h = PlacementHashCombine(h, l.latticeVersion);
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint8_t>(l.tier)) << 32) | (static_cast<uint64_t>(l.essential) << 16) | l.footprintLog2);
			h = PlacementHashCombine(h, static_cast<uint32_t>(l.density));
			h = PlacementHashCombine(h, (static_cast<uint64_t>(l.exclusionGroup) << 32) | static_cast<uint32_t>(l.priority));
			h = PlacementHashCombine(h, static_cast<uint32_t>(l.priorityRadius));
			h = PlacementHashCombine(h, l.biomeId);
			if (l.biomeLayer != static_cast<uint8_t>(PlacementWorldDataLayer::BiomeId))
			{
				h = PlacementHashCombine(h, 0x42494F4Dull ^ l.biomeLayer); // 既定(BiomeId 層)のときは混ぜない = 既存の入力ハッシュ / 焼き結果を保つ
			}
			for (const PlacementSpeciesDesc& s : l.species)
			{
				h = PlacementHashCombine(h, PlacementHashCombine(s.meshGuid.low, s.meshGuid.high));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(s.weight)) << 32) | static_cast<uint8_t>(s.collider));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(s.colliderRadius)) << 32) | static_cast<uint32_t>(s.colliderHalfHeight));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(s.sizeByViabilityMin)) << 32) | static_cast<uint32_t>(s.sizeByViabilityMax));
			}
			h = PlacementHashCombine(h, HashPlacementViabilityProgram(l.viability));
			const PlacementRulesDesc& r{ l.rules };
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(r.alignToNormal)) << 32) | static_cast<uint8_t>(r.yaw));
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(r.scaleMin)) << 32) | static_cast<uint32_t>(r.scaleMax));
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(r.sink)) << 32) | static_cast<uint8_t>(r.collision));
			h = PlacementHashCombine(h, (static_cast<uint64_t>(r.attempts) << 32) | static_cast<uint32_t>(r.maxProtrusion));
			h = PlacementHashCombine(h, static_cast<uint32_t>(r.slopeLimitTan));
			h = PlacementHashCombine(h, (static_cast<uint64_t>(l.budget.maxPerSector) << 8) | l.budget.qualityTier);
			for (const uint32_t c : l.children)
			{
				h = PlacementHashCombine(h, c);
			}
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(l.childOffsetMax)) << 8) | l.childCount);
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(l.rootPatchRadius)) << 32) | static_cast<uint32_t>(l.rootPatchHeight));
			return h;
		}
	}

	const PlacedSectorResult* PlacementBakeResult::Sector(const int32_t sx, const int32_t sz) const noexcept
	{
		if (sx < 0 || sz < 0 || static_cast<uint32_t>(sx) >= sectorsX || static_cast<uint32_t>(sz) >= sectorsZ)
		{
			return nullptr;
		}
		const size_t index{ static_cast<size_t>(sz) * sectorsX + static_cast<size_t>(sx) };
		return index < sectors.size() ? &sectors[index] : nullptr;
	}

	void SelectPlacementBakeSectors(const PlacementBakeInput& input, const PlacementBakeResult& previous,
		const PlacementSectorRegion& region, const bool forceRegion, std::vector<uint32_t>& out)
	{
		std::vector<uint32_t> seeds{};
		for (uint32_t s = 0; s < previous.sectors.size(); ++s)
		{
			const int32_t sx{ static_cast<int32_t>(s % previous.sectorsX) }, sz{ static_cast<int32_t>(s / previous.sectorsX) };
			if (region.IsValid() && !region.Contains(sx, sz))
			{
				continue;
			}
			if (forceRegion || HashPlacementSectorInput(input, sx, sz) != previous.sectors[s].inputHash)
			{
				seeds.push_back(s);
			}
		}
		ExpandPlacementDirtySectors(previous.sectorsX, previous.sectorsZ, Span<const uint32_t>{ seeds.data(), seeds.size() }, out);
		std::sort(out.begin(), out.end());
		out.erase(std::unique(out.begin(), out.end()), out.end());
	}

	void ExpandPlacementDirtySectors(const uint32_t sectorsX, const uint32_t sectorsZ, const Span<const uint32_t> dirty, std::vector<uint32_t>& out)
	{
		out.clear();
		for (const uint32_t s : dirty)
		{
			if (s >= sectorsX * sectorsZ)
			{
				continue;
			}
			out.push_back(s);
			const int32_t sx{ static_cast<int32_t>(s % sectorsX) }, sz{ static_cast<int32_t>(s / sectorsX) };
			if (!IsPlacementSectorPhaseA(sx, sz))
			{
				continue;
			}
			for (int32_t dz = -1; dz <= 1; ++dz)
			{
				for (int32_t dx = -1; dx <= 1; ++dx)
				{
					const int32_t nx{ sx + dx }, nz{ sz + dz };
					if ((dx == 0 && dz == 0) || nx < 0 || nz < 0 || static_cast<uint32_t>(nx) >= sectorsX || static_cast<uint32_t>(nz) >= sectorsZ)
					{
						continue;
					}
					if (!IsPlacementSectorPhaseA(nx, nz))
					{
						out.push_back(static_cast<uint32_t>(nz) * sectorsX + static_cast<uint32_t>(nx));
					}
				}
			}
		}
		std::sort(out.begin(), out.end());
		out.erase(std::unique(out.begin(), out.end()), out.end());
	}

	void BakePlacementSectors(const PlacementBakeInput& input, const Span<const uint32_t> sectors, PlacementBakeResult& inout)
	{
		if (input.worldData == nullptr)
		{
			return;
		}
		const uint32_t sectorsX{ input.worldData->sectorsX }, sectorsZ{ input.worldData->sectorsZ };
		if (inout.sectorsX != sectorsX || inout.sectorsZ != sectorsZ || inout.sectors.size() != static_cast<size_t>(sectorsX) * sectorsZ)
		{
			inout.sectorsX = sectorsX;
			inout.sectorsZ = sectorsZ;
			inout.sectors.assign(static_cast<size_t>(sectorsX) * sectorsZ, PlacedSectorResult{});
			for (uint32_t s = 0; s < inout.sectors.size(); ++s)
			{
				inout.sectors[s].sectorX = static_cast<int32_t>(s % sectorsX);
				inout.sectors[s].sectorZ = static_cast<int32_t>(s / sectorsX);
			}
		}
		// 相 A → 相 B(相 B は相 A の最終集合を入力にする)
		for (int pass = 0; pass < 2; ++pass)
		{
			std::vector<PlacementCollider> neighbours{};
			for (const uint32_t s : sectors)
			{
				if (s >= inout.sectors.size())
				{
					continue;
				}
				const int32_t sx{ static_cast<int32_t>(s % sectorsX) }, sz{ static_cast<int32_t>(s / sectorsX) };
				const bool phaseA{ IsPlacementSectorPhaseA(sx, sz) };
				if ((pass == 0) != phaseA)
				{
					continue;
				}
				if (!phaseA)
				{
					CollectNeighbourColliders(input, inout, sx, sz, neighbours);
				}
				else
				{
					neighbours.clear();
				}
				SolveSector(input, sx, sz, sectorsX, Span<const PlacementCollider>{ neighbours.data(), neighbours.size() }, inout.sectors[s]);
			}
		}
	}

	PlacementBakeResult BakePlacementFull(const PlacementBakeInput& input)
	{
		PlacementBakeResult result{};
		if (input.worldData == nullptr)
		{
			return result;
		}
		std::vector<uint32_t> all(static_cast<size_t>(input.worldData->sectorsX) * input.worldData->sectorsZ);
		for (uint32_t i = 0; i < all.size(); ++i)
		{
			all[i] = i;
		}
		BakePlacementSectors(input, Span<const uint32_t>{ all.data(), all.size() }, result);
		return result;
	}

	uint64_t HashPlacementLayers(const Span<const PlacementLayerDesc> layers)
	{
		uint64_t h{ PlacementMix64(0x4C415945ull) };
		for (const PlacementLayerDesc& l : layers)
		{
			h = PlacementHashCombine(h, HashLayer(l));
		}
		return h;
	}

	uint64_t HashPlacementSectorInput(const PlacementBakeInput& input, const int32_t sx, const int32_t sz)
	{
		uint64_t h{ PlacementHashCombine(PlacementMix64(0x53454354ull), input.seed) };
		h = PlacementHashCombine(h, HashPlacementLayers(input.layers));
		h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(sx)) << 32) | static_cast<uint32_t>(sz));
		for (const PlacementOverride& o : input.overrides)
		{
			// 全 Delete/Move の除外 ID と、このセクタの固定個体
			if (o.op == PlacementOverrideOp::Delete || o.op == PlacementOverrideOp::Move)
			{
				h = PlacementHashCombine(h, o.candidateId);
			}
			if ((o.op == PlacementOverrideOp::Move || o.op == PlacementOverrideOp::Pin) && o.currentSectorX == sx && o.currentSectorZ == sz)
			{
				h = PlacementHashCombine(h, o.candidateId);
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(o.x)) << 32) | static_cast<uint32_t>(o.z));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(o.y)) << 32) | static_cast<uint32_t>(o.scale));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(o.rotation) << 32) | (static_cast<uint64_t>(o.layerIndex) << 16) | o.speciesIndex);
			}
		}
		if (input.worldData != nullptr)
		{
			for (uint32_t layer = 0; layer < kPlacementWorldDataLayerCount; ++layer)
			{
				const PlacementWorldDataLayerView& v{ input.worldData->layers[layer] };
				if (v.data == nullptr || v.texelsPerSector == 0)
				{
					continue;
				}
				// セクタ範囲 + 1 テクセル(双一次・法線のハロ)
				const int32_t x0{ sx * static_cast<int32_t>(v.texelsPerSector) - 1 }, x1{ (sx + 1) * static_cast<int32_t>(v.texelsPerSector) + 1 };
				const int32_t z0{ sz * static_cast<int32_t>(v.texelsPerSector) - 1 }, z1{ (sz + 1) * static_cast<int32_t>(v.texelsPerSector) + 1 };
				for (int32_t z = z0; z <= z1; ++z)
				{
					for (int32_t x = x0; x <= x1; ++x)
					{
						uint32_t t{ 0 };
						(void)PlacementLoadTexel(*input.worldData, static_cast<PlacementWorldDataLayer>(layer), x, z, t);
						h = PlacementHashCombine(h, t);
					}
				}
			}
			h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(input.worldData->heightOffset)) << 32) | static_cast<uint32_t>(input.worldData->heightScale));
		}
		return h;
	}

	void CollectPlacementRootPatches(const PlacementBakeResult& result, const Span<const PlacementLayerDesc> layers, std::vector<PlacementRootPatch>& out)
	{
		out.clear();
		for (const PlacedSectorResult& s : result.sectors)
		{
			for (const PlacedInstanceResult& inst : s.instances)
			{
				if (inst.layerIndex >= layers.size())
				{
					continue;
				}
				const PlacementLayerDesc& layer{ layers[inst.layerIndex] };
				if (layer.rootPatchRadius <= 0)
				{
					continue;
				}
				PlacementRootPatch p{};
				p.x = inst.x;
				p.z = inst.z;
				p.radius = FixedMul(layer.rootPatchRadius, inst.scale);
				p.height = layer.rootPatchHeight;
				p.layerIndex = inst.layerIndex;
				out.push_back(p);
			}
		}
	}

	void BuildPlacementOccupancy(const PlacementBakeResult& result, const Span<const PlacementLayerDesc> layers, std::vector<uint8_t>& out, uint32_t& outWidth, uint32_t& outHeight)
	{
		constexpr uint32_t kTexelsPerSector{ 128 }; // 1 m
		outWidth = result.sectorsX * kTexelsPerSector + 1;
		outHeight = result.sectorsZ * kTexelsPerSector + 1;
		out.assign(static_cast<size_t>(outWidth) * outHeight, 0);
		for (const PlacedSectorResult& s : result.sectors)
		{
			for (const PlacedInstanceResult& inst : s.instances)
			{
				if (inst.layerIndex >= layers.size() || inst.speciesIndex >= layers[inst.layerIndex].species.size())
				{
					continue;
				}
				const Fixed r{ FixedMul(layers[inst.layerIndex].species[inst.speciesIndex].colliderRadius, inst.scale) };
				// テクセル = m(1 m 格子)
				const int32_t x0{ FixedFloor(inst.x - r) }, x1{ FixedFloor(inst.x + r) + 1 };
				const int32_t z0{ FixedFloor(inst.z - r) }, z1{ FixedFloor(inst.z + r) + 1 };
				for (int32_t z = z0; z <= z1; ++z)
				{
					if (z < 0 || static_cast<uint32_t>(z) >= outHeight)
					{
						continue;
					}
					for (int32_t x = x0; x <= x1; ++x)
					{
						if (x < 0 || static_cast<uint32_t>(x) >= outWidth)
						{
							continue;
						}
						if (FixedWithin(FixedDistSq(FixedFromInt(x) - inst.x, FixedFromInt(z) - inst.z), r))
						{
							out[static_cast<size_t>(z) * outWidth + static_cast<size_t>(x)] = 255;
						}
					}
				}
			}
		}
	}

	bool PlacementResultsEqual(const PlacementBakeResult& a, const PlacementBakeResult& b) noexcept
	{
		if (a.sectorsX != b.sectorsX || a.sectorsZ != b.sectorsZ || a.sectors.size() != b.sectors.size())
		{
			return false;
		}
		for (size_t s = 0; s < a.sectors.size(); ++s)
		{
			const PlacedSectorResult& sa{ a.sectors[s] };
			const PlacedSectorResult& sb{ b.sectors[s] };
			if (sa.sectorX != sb.sectorX || sa.sectorZ != sb.sectorZ || sa.instances.size() != sb.instances.size())
			{
				return false;
			}
			for (size_t i = 0; i < sa.instances.size(); ++i)
			{
				const PlacedInstanceResult& ia{ sa.instances[i] };
				const PlacedInstanceResult& ib{ sb.instances[i] };
				if (ia.candidateId != ib.candidateId || ia.parentId != ib.parentId || ia.layerIndex != ib.layerIndex || ia.speciesIndex != ib.speciesIndex
					|| ia.x != ib.x || ia.y != ib.y || ia.z != ib.z || ia.scale != ib.scale || ia.rotation != ib.rotation
					|| ia.viability != ib.viability || ia.seed != ib.seed || ia.flags != ib.flags || ia.depth != ib.depth)
				{
					return false;
				}
			}
		}
		return true;
	}

	uint64_t HashPlacementResult(const PlacementBakeResult& result) noexcept
	{
		uint64_t h{ PlacementMix64(0x52455355ull) };
		h = PlacementHashCombine(h, (static_cast<uint64_t>(result.sectorsX) << 32) | result.sectorsZ);
		for (const PlacedSectorResult& s : result.sectors)
		{
			h = PlacementHashCombine(h, static_cast<uint32_t>(s.instances.size()));
			for (const PlacedInstanceResult& i : s.instances)
			{
				h = PlacementHashCombine(h, i.candidateId);
				h = PlacementHashCombine(h, i.parentId);
				h = PlacementHashCombine(h, (static_cast<uint64_t>(i.layerIndex) << 32) | i.speciesIndex);
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(i.x)) << 32) | static_cast<uint32_t>(i.z));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(static_cast<uint32_t>(i.y)) << 32) | static_cast<uint32_t>(i.scale));
				h = PlacementHashCombine(h, (static_cast<uint64_t>(i.rotation) << 32) | (static_cast<uint64_t>(i.viability) << 16) | i.seed);
				h = PlacementHashCombine(h, (static_cast<uint64_t>(i.flags) << 8) | i.depth);
			}
		}
		return h;
	}
}
