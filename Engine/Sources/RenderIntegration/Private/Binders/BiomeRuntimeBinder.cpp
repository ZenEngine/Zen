#include "BinderCommon.h"
#include "TerrainLookup.h" // FindFirstTerrain(World の最初の有効な地形)
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/FoliageFeature.h> // FoliageScatterDesc(範囲の宣言の形)
#include <ZnRenderer/PlacementViabilityGpu.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnEngine/Components/BiomeComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Assets/ResBiome.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnPlacementCook/PlacementHash.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		constexpr float kFixedToFloat{ 1.0f / 65536.0f };

		struct BiomeRangeBinding final
		{
			FoliageScatterObjectId scatter{};    // 描画側の範囲(無効 = 無い)
			TResourcePtr<ResStaticMesh> mesh{};  // 送った世代のメッシュのピン(GPU 実体の寿命 = その世代の資産の寿命)
			Guid meshId{};
			std::vector<Guid> materialIds{};
			bool unresolved{ false };
		};

		struct BiomeBindingState final
		{
			std::vector<BiomeRangeBinding> ranges{};
			uint32_t pickingId{ 0 };
			uint64_t entityRaw{ 0 };
			Guid biomeId{};
			Guid terrainId{};
			bool unresolved{ false };
			bool selected{ false };
			bool assetsChanged{ false }; // 参照アセットの変化で再同期に入った(その場更新をせず全構築する)
			TArray<TResourcePtr<ResMaterial>> noOverrides{};
			TerrainGenerationRef terrainHold{}; // WorldData テーブルを CS 定数へ写した世代の保持(ResourceGenerationSwap.md §2.6)
		};

		/**
		* BiomeComponent → 植生の範囲(viability モード。ProceduralLandscape.md §7 Runtime tier)。
		* **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 範囲の宣言・メッシュのキー・
		* 外す ID・選択の変更をコマンドで積むだけ(取る / その場で更新するのは FoliageFeature::SetScatter)。
		* バイオーム product(レシピ)の Runtime tier レイヤーごと・種ごとに 1 範囲を予約し、命令列と規則を CS 定数へ渡す。
		* 地形 = World の最初の有効な TerrainComponent(高さ/WorldData の真実。TerrainLookup.h)。タイルキャッシュは持たない(毎フレーム
		* ハッシュ再生成 = 既存散布と同じ契約。WorldData は全ノード常駐なので §4.4 の保留規則は不要)。
		*/
		class BiomeRuntimeRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit BiomeRuntimeRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~BiomeRuntimeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return BiomeComponent::StaticTypeInfo(); }

			void Release(const ComponentHandle componentHandle) override
			{
				const auto it{ _bindings.find(componentHandle.serial) };
				if (it == _bindings.end())
				{
					return;
				}
				ReleaseScatters(it->second);
				_context.picking.Free(it->second.pickingId);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseScatters(binding);
					_context.picking.Free(binding.pickingId);
				}
				_bindings.clear();
			}

			void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out) override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (IsAffected(binding, change))
					{
						binding.assetsChanged = true;
						out.push_back(binding.entityRaw);
					}
				}
			}

			void ClearSelection() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (!binding.selected)
					{
						continue;
					}
					binding.selected = false;
					for (BiomeRangeBinding& range : binding.ranges)
					{
						PushFoliageScatterSelected(_context, range.scatter, false);
					}
				}
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end() && it->second.selected != selected)
				{
					it->second.selected = selected;
					for (BiomeRangeBinding& range : it->second.ranges)
					{
						PushFoliageScatterSelected(_context, range.scatter, selected);
					}
				}
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				BiomeComponent& component{ *Cast<BiomeComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				BiomeBindingState& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				// 前回の範囲は並び順(レイヤー × 種)で新しい宣言と突き合わせ、同じ並び位置なら同じ ID で状態を送る
				// (形が同じなら適用側がその場更新する。Sync は transform 変化や無関係な再同期でも呼ばれる = 毎回取り直さない)。
				std::vector<BiomeRangeBinding> previous{ std::move(binding.ranges) };
				binding.ranges.clear();
				const bool assetsChanged{ binding.assetsChanged };
				binding.assetsChanged = false;
				const auto releasePrevious{ [&]() {
					for (BiomeRangeBinding& range : previous)
					{
						ReleaseFoliageScatter(_context, range.scatter);
					}
				} };

				TResourcePtr<ResBiome> biome{ component.Biome() };
				if (!biome && !biome.GetResourceId().IsValid())
				{
					releasePrevious();
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				binding.biomeId = biome.GetResourceId();
				if (biome.GetResourceId().IsValid())
				{
					TResourcePtr<ResBiome> fresh{ _context.resources.TryGet<ResBiome>(ResourceId{ biome.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (fresh && fresh.Get() != biome.Get())
					{
						biome = std::move(fresh);
						component.SetBiome(biome);
					}
				}
				const ResBiome* recipe{ biome ? biome.Get() : nullptr };
				if (recipe == nullptr || !recipe->IsLoaded())
				{
					releasePrevious();
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}
				binding.unresolved = false;

				// 地形(WorldData)= World の最初の有効な TerrainComponent(TerrainLookup.h)。無ければ生成できない(Tracked のまま Ready を待つ)。
				const FirstTerrainLookup terrainLookup{ FindFirstTerrain(_context.world, _context.resources) };
				if (terrainLookup.component != nullptr)
				{
					binding.terrainId = terrainLookup.terrainId; // 有効な参照が 1 つも無いときは前回の id を保つ(従来どおり)
				}
				const ResTerrain* terrain{ terrainLookup.terrain };
				const Vector3f& terrainTranslation{ terrainLookup.translation };
				const TerrainRenderResource* terrainResource{ terrain != nullptr ? _context.bridge.ResolveTerrain(*terrain) : nullptr };
				if (terrain == nullptr || terrainResource == nullptr || !terrainResource->WorldData().IsValid())
				{
					releasePrevious();
					binding.terrainHold.Reset();
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}
				binding.terrainHold = _context.bridge.HoldTerrain(*terrainResource);
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				const TerrainProduct& product{ *terrain->Product() };
				const float terrainW{ static_cast<float>(product.sectorsX) * product.sampleSpacing * kTerrainQuadsPerNode };
				const float terrainH{ static_cast<float>(product.sectorsZ) * product.sampleSpacing * kTerrainQuadsPerNode };
				const Vector3f terrainCenter{ product.originX + terrainTranslation.GetX() + terrainW * 0.5f, product.originY + terrainTranslation.GetY(),
					product.originZ + terrainTranslation.GetZ() + terrainH * 0.5f };
				const float terrainRadius{ 0.5f * std::sqrt(terrainW * terrainW + terrainH * terrainH) + 1.0f };

				const Span<const PlacementLayerDesc> layers{ recipe->Layers() };
				for (const uint32_t layerIndex : recipe->RuntimeLayers())
				{
					const PlacementLayerDesc& layer{ layers[layerIndex] };
					// 種の重み → hash 区間
					float totalWeight{ 0.0f };
					for (const PlacementSpeciesDesc& species : layer.species)
					{
						totalWeight += (std::max)(static_cast<float>(species.weight) * kFixedToFloat, 0.0f);
					}
					float accum{ 0.0f };
					for (uint32_t s = 0; s < layer.species.size(); ++s)
					{
						const PlacementSpeciesDesc& species{ layer.species[s] };
						const float w{ (std::max)(static_cast<float>(species.weight) * kFixedToFloat, 0.0f) };
						const float lo{ totalWeight > 0.0f ? accum / totalWeight : 0.0f };
						accum += w;
						const float hi{ totalWeight > 0.0f ? accum / totalWeight : 1.0f };
						BiomeRangeBinding range{};
						range.meshId = species.meshGuid;
						if (!range.meshId.IsValid() || hi <= lo)
						{
							continue;
						}
						const TResourcePtr<ResStaticMesh> mesh{ _context.resources.TryGet<ResStaticMesh>(ResourceId{ range.meshId }, LoadPolicy::SelfOnly) };
						const StaticMeshRenderResource* resource{ mesh ? _context.bridge.ResolveMesh(*mesh) : nullptr };
						if (resource == nullptr)
						{
							range.unresolved = true;
							binding.ranges.push_back(range);
							continue;
						}
						uint32_t slotCount{ 1 };
						for (const SubMesh& subMesh : resource->SubMeshes())
						{
							slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
						}
						SlotMaterialResolution materials{ ResolveSlotMaterials(_context, slotCount, binding.noOverrides, mesh->DefaultMaterials()) };
						range.unresolved = materials.unresolved;
						range.materialIds = std::move(materials.materialIds);

						FoliageScatterDesc desc{}; // desc.mesh は入れない(メッシュはキーで送る)
						desc.slotMaterials = std::move(materials.slots);
						desc.center = terrainCenter;
						desc.radius = terrainRadius;
						desc.seed = static_cast<uint32_t>(PlacementHashCombine(static_cast<uint64_t>(component.Seed()), layer.layerGuid.low) & 0xFFFFFFFFu);
						desc.generationRadius = (std::max)(component.GenerationRadius(), 1.0f);
						desc.maxInstances = static_cast<uint32_t>((std::max)(component.MaxInstancesPerLayer(), 64));
						desc.footprintCellSize = 128.0f / static_cast<float>(1u << (std::min)(static_cast<uint32_t>(layer.footprintLog2), kPlacementMaxFootprintLog2));
						desc.acceptProbability = static_cast<float>(layer.density) * kFixedToFloat * desc.footprintCellSize * desc.footprintCellSize / 100.0f;
						desc.speciesLo = lo;
						desc.speciesHi = hi;
						desc.viabilityProgram = PackPlacementProgram(layer.viability);
						desc.viabilityCurvePoints = layer.viability.curvePoints;
						if (desc.viabilityProgram.empty())
						{
							// 空の命令列 = viability 1(CPU 実装と同じ)。GPU 側の「無し」判定を避けるため Const 1 → Output を置く。
							PlacementViabilityProgram one{};
							PlacementInstr c{};
							c.op = PlacementOpCode::Const;
							c.p0 = kFixedOne;
							one.instrs.push_back(c);
							PlacementInstr out{};
							out.op = PlacementOpCode::Output;
							one.instrs.push_back(out);
							desc.viabilityProgram = PackPlacementProgram(one);
						}
						desc.heightOffsetFixed = static_cast<int32_t>(std::lround(static_cast<double>(product.heightOffset) * 65536.0));
						desc.heightScaleFixed = static_cast<int32_t>(std::lround(static_cast<double>(product.heightScale) * 65536.0));
						desc.minScale = static_cast<float>(layer.rules.scaleMin) * kFixedToFloat;
						desc.maxScale = static_cast<float>(layer.rules.scaleMax) * kFixedToFloat;
						desc.randomYaw = layer.rules.yaw != PlacementYawMode::Slope;
						desc.sinkDepth = static_cast<float>(layer.rules.sink) * kFixedToFloat;
						desc.alignToNormal = static_cast<float>(layer.rules.alignToNormal) * kFixedToFloat;
						desc.slopeLimitTan = static_cast<float>(layer.rules.slopeLimitTan) * kFixedToFloat;
						desc.sizeByViabilityMin = static_cast<float>(species.sizeByViabilityMin) * kFixedToFloat;
						desc.sizeByViabilityMax = static_cast<float>(species.sizeByViabilityMax) * kFixedToFloat;
						desc.biomeId = layer.biomeId;
						desc.biomeSlot = layer.biomeLayer; // PlacementWorldDataLayer と GPU 行は同じ番号
						desc.useOccupancy = true;
						desc.cullDistance = component.CullDistance();
						desc.fadeWidth = component.FadeWidth();
						desc.windStrengthScale = component.WindStrengthScale();
						desc.windSpeedScale = component.WindSpeedScale();
						desc.impostorDistance = component.ImpostorDistance();
						desc.impostorFadeWidth = component.ImpostorFadeWidth();
						desc.pickingId = binding.pickingId;
						desc.worldData = terrainResource->WorldData();
						desc.worldData.originX += terrainTranslation.GetX();
						desc.worldData.originZ += terrainTranslation.GetZ();
						desc.worldData.heightOffset += terrainTranslation.GetY();
						// 同じ並び位置の前回の範囲があれば、その ID を引き継ぐ(適用側が、その場更新できれば取り直さない。
						// 命令列/曲線は内容比較。参照アセットの変化で入った同期は取り直させる)。
						const size_t position{ binding.ranges.size() };
						const bool reused{ position < previous.size() && previous[position].scatter.IsValid() };
						if (reused)
						{
							range.scatter = previous[position].scatter;
							previous[position].scatter = FoliageScatterObjectId{};
						}
						else
						{
							range.scatter = _context.objectIds.foliageScatters.Allocate();
						}
						FoliageScatterState scatterState{};
						scatterState.object = range.scatter;
						scatterState.mesh = RenderAssetKey{ mesh->SourceGuid(), mesh->Generation() };
						scatterState.desc = std::move(desc);
						scatterState.forceReacquire = assetsChanged;
						PushFoliageScatter(_context, std::move(scatterState));
						if (!reused && binding.selected)
						{
							PushFoliageScatterSelected(_context, range.scatter, true); // 作るコマンドの後に、選択を付ける
						}
						range.mesh = mesh; // 送った世代を生かす
						binding.ranges.push_back(std::move(range));
					}
				}
				releasePrevious(); // 使い回されなかった前回範囲を返す
				return ComponentSyncResult::Tracked;
			}

		private:
			void ReleaseScatters(BiomeBindingState& binding)
			{
				for (BiomeRangeBinding& range : binding.ranges)
				{
					ReleaseFoliageScatter(_context, range.scatter);
					range.mesh = TResourcePtr<ResStaticMesh>{}; // 外すコマンドを積んだ後に放す
				}
			}

			[[nodiscard]] static bool IsAffected(const BiomeBindingState& binding, const RenderAssetChange& change) noexcept
			{
				switch (change.kind)
				{
				case RenderAssetChange::Kind::Ready:
					if (change.typeId == ResBiome::kTypeId) { return binding.biomeId == change.id; }
					// 地形は自分が参照する地形の Ready だけ(未解決で地形待ち = まだ範囲を持たないときは、どの地形でも再試行)。
					if (change.typeId == ResTerrain::kTypeId) { return binding.terrainId == change.id || binding.unresolved; }
					for (const BiomeRangeBinding& range : binding.ranges)
					{
						if (change.typeId == ResStaticMesh::kTypeId && range.meshId == change.id) { return true; }
						if (change.typeId == ResMaterial::kTypeId && range.unresolved && ContainsGuid(range.materialIds, change.id)) { return true; }
					}
					return binding.unresolved;
				case RenderAssetChange::Kind::Reloaded:
					if (change.typeId == ResBiome::kTypeId) { return binding.biomeId == change.id; }
					if (change.typeId == ResTerrain::kTypeId) { return binding.terrainId == change.id; }
					for (const BiomeRangeBinding& range : binding.ranges)
					{
						if (change.typeId == ResStaticMesh::kTypeId && range.meshId == change.id) { return true; }
						if (change.typeId == ResMaterial::kTypeId && ContainsGuid(range.materialIds, change.id)) { return true; }
					}
					return false;
				case RenderAssetChange::Kind::PathRegistered:
					if (binding.unresolved) { return true; }
					for (const BiomeRangeBinding& range : binding.ranges)
					{
						if (range.unresolved) { return true; }
					}
					return false;
				}
				return false;
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, BiomeBindingState> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateBiomeRuntimeRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<BiomeRuntimeRenderBinder>(context);
	}
}
