#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnPlacementCook/PlacementTypes.h> // PlacedInstanceFlags
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		/** 型(メッシュ)1 つ = FoliageFeature の範囲 1 つ。 */
		struct PlacedTypeBinding final
		{
			FoliageScatterHandle scatter{};
			TResourcePtr<ResStaticMesh> mesh{};
			Guid meshId{};
			std::vector<Guid> materialIds{};
			const StaticMeshRenderResource* syncedResource{ nullptr }; // 前回の全構築で使った GPU 実体(null = 描かない型)
			bool unresolved{ false };
		};

		struct PlacedBindingState final
		{
			std::vector<PlacedTypeBinding> types{};
			uint32_t pickingId{ 0 };
			uint64_t entityRaw{ 0 };
			Guid placedId{};
			bool unresolved{ false }; // product 未ロード
			bool selected{ false };
			bool assetsChanged{ false }; // 参照アセットの変化で再同期に入った(その場更新をせず全構築する)
			TResourcePtr<ResPlacedInstances> syncedProduct{}; // 前回の全構築の product(ピンしてアドレスの再利用を防ぐ)
			int32_t syncedTier{ -1 };
			TArray<TResourcePtr<ResMaterial>> noOverrides{};
		};

		/**
		* PlacedInstancesComponent → FoliageFeature(焼き込みモード)。product の型テーブルごとに 1 範囲を予約し、
		* 全セクタの 16B レコードを型別に集めて GPU の元バッファへ上げる(CPU に行列は作らない。§6.6)。
		* 品質 tier / essential の間引きはここ(投入前)。World Partition 連動のセクタ単位常駐は後段(全セクタ常駐)。
		*/
		class PlacedInstancesRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PlacedInstancesRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _foliage{ context.scene.GetFoliageFeature() }
				, _meshletScene{ context.scene.GetMeshletScene() }
			{
			}

			~PlacedInstancesRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return PlacedInstancesComponent::StaticTypeInfo();
			}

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
					binding.selected = false;
					for (PlacedTypeBinding& type : binding.types)
					{
						_foliage.SetSelected(type.scatter, false);
					}
				}
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					it->second.selected = selected;
					for (PlacedTypeBinding& type : it->second.types)
					{
						_foliage.SetSelected(type.scatter, selected);
					}
				}
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				PlacedInstancesComponent& component{ *Cast<PlacedInstancesComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				PlacedBindingState& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				// product の解決(staleness 規則: 正本を引く/差し替え/未解決は Ready 待ち)。
				TResourcePtr<ResPlacedInstances> placed{ component.Placed() };
				if (!placed && !placed.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				binding.placedId = placed.GetResourceId();
				if (placed.GetResourceId().IsValid())
				{
					TResourcePtr<ResPlacedInstances> fresh{
						_context.resources.TryGet<ResPlacedInstances>(ResourceId{ placed.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (!fresh)
					{
						// 正本が引けない(再ロード待ち等)。component が握る旧世代は描かない = 範囲を返して Ready を待つ。
						MarkUnresolved(binding);
						return ComponentSyncResult::Tracked;
					}
					if (fresh.Get() != placed.Get())
					{
						placed = std::move(fresh);
						component.SetPlaced(placed);
					}
				}
				const ResPlacedInstances* product{ placed ? placed.Get() : nullptr };
				if (product == nullptr || !product->IsLoaded())
				{
					MarkUnresolved(binding);
					return ComponentSyncResult::Tracked;
				}
				binding.unresolved = false;
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}

				// 型ごとの結線(メッシュ/マテリアル)。型数が変わる = product が変わった = 全構築(先に範囲を返す)。
				const Span<const PlacementTypeRecord> types{ product->Types() };
				if (binding.types.size() != types.size())
				{
					ReleaseScatters(binding);
					binding.types.resize(types.size());
				}
				std::vector<const StaticMeshRenderResource*> resources(types.size(), nullptr);
				std::vector<std::vector<MeshMaterialBinding>> slots(types.size());
				for (uint32_t t = 0; t < types.size(); ++t)
				{
					PlacedTypeBinding& type{ binding.types[t] };
					type.meshId = types[t].meshGuid;
					type.unresolved = false;
					if (!type.meshId.IsValid())
					{
						type.mesh = TResourcePtr<ResStaticMesh>{};
						continue;
					}
					TResourcePtr<ResStaticMesh> fresh{ _context.resources.TryGet<ResStaticMesh>(ResourceId{ type.meshId }, LoadPolicy::SelfOnly) };
					if (!fresh)
					{
						// 正本が引けない(再インポートで旧世代が detach 済み等)。旧参照から GPU 実体を引かない
						// (切り離された ResStaticMesh のブリッジ実体は破棄済みの可能性がある)= この型は Ready まで描かない。
						type.mesh = TResourcePtr<ResStaticMesh>{};
						type.unresolved = true;
						continue;
					}
					type.mesh = std::move(fresh);
					const StaticMeshRenderResource* resource{ _context.bridge.ResolveMesh(*type.mesh) };
					if (resource == nullptr)
					{
						type.unresolved = true;
						continue;
					}
					uint32_t slotCount{ 1 };
					for (const SubMesh& subMesh : resource->SubMeshes())
					{
						slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
					}
					SlotMaterialResolution materials{
						ResolveSlotMaterials(_context, slotCount, binding.noOverrides, type.mesh->DefaultMaterials()) };
					type.unresolved = materials.unresolved;
					type.materialIds = std::move(materials.materialIds);
					slots[t] = std::move(materials.slots);
					resources[t] = resource;
				}

				const PlacementProduct& root{ *product->Product() };
				const int32_t tier{ std::clamp(component.QualityTier(), 0, 2) };
				// 毎フレーム定数(entity の平行移動・フェード・インポスタ距離)。全構築とその場更新で共有する。
				const auto fillParams{ [&](FoliageScatterDesc& desc, const uint32_t t) {
					desc.mesh = resources[t];
					desc.slotMaterials = slots[t];
					desc.center = state.translation;
					desc.placedOrigin = Vector3f{ root.originX + state.translation.GetX(), root.originY + state.translation.GetY(), root.originZ + state.translation.GetZ() };
					desc.placedSectorSize = root.sectorSize;
					desc.cullDistance = component.CullDistance();
					desc.fadeWidth = component.FadeWidth();
					desc.impostorDistance = component.ImpostorDistance();
					desc.impostorFadeWidth = component.ImpostorFadeWidth();
					desc.maxInstances = 0;
					desc.pickingId = binding.pickingId;
				} };

				// その場更新: product・品質 tier・型ごとの GPU 実体が前回の全構築と同じなら、レコード列は同一 =
				// 範囲/元バッファを取り直さず定数だけ差し替える(gizmo ドラッグ等の transform 変化で毎回 Release →
				// Acquire すると、全レコードの再収集と再アップロードが走る)。
				bool sameInputs{ !binding.assetsChanged && binding.syncedProduct && binding.syncedProduct.Get() == product
					&& binding.syncedTier == tier };
				for (uint32_t t = 0; sameInputs && t < types.size(); ++t)
				{
					sameInputs = binding.types[t].syncedResource == resources[t];
				}
				if (sameInputs)
				{
					bool updated{ true };
					for (uint32_t t = 0; updated && t < types.size(); ++t)
					{
						PlacedTypeBinding& type{ binding.types[t] };
						if (resources[t] == nullptr || !type.scatter.IsValid())
						{
							continue; // 描かない型/レコード無し/予約拒否の型はそのまま
						}
						FoliageScatterDesc desc{};
						fillParams(desc, t);
						updated = _foliage.TryUpdateInPlace(type.scatter, desc, true);
					}
					if (updated)
					{
						return ComponentSyncResult::Tracked;
					}
				}

				// 全構築: 範囲を返してから全セクタのレコードを型別に集める(品質 tier / essential の間引きはここ)。
				ReleaseScatters(binding);
				binding.assetsChanged = false;
				const Span<const PlacementSectorRecord> sectors{ product->Sectors() };
				std::vector<FoliageScatterDesc> descs(types.size());
				std::vector<PlacedInstanceProduct> sectorInstances{};
				for (uint32_t s = 0; s < sectors.size(); ++s)
				{
					const PlacementSectorRecord& sector{ sectors[s] };
					if (sector.instanceCount == 0 || !product->ReadSectorInstances(s, sectorInstances))
					{
						continue;
					}
					FoliagePlacedSectorGpu gpuSector{};
					gpuSector.baseX = static_cast<float>(sector.sectorX) * root.sectorSize;
					gpuSector.baseZ = static_cast<float>(sector.sectorZ) * root.sectorSize;
					gpuSector.minY = sector.minY;
					gpuSector.rangeY = sector.rangeY;
					std::vector<uint32_t> sectorSlot(types.size(), 0xFFFFFFFFu);
					for (const PlacedInstanceProduct& inst : sectorInstances)
					{
						if (inst.type >= types.size() || resources[inst.type] == nullptr)
						{
							continue;
						}
						const bool essential{ (inst.flags & kPlacedFlagEssential) != 0 };
						if (!essential && static_cast<int32_t>(inst.flags & kPlacedFlagQualityMask) > tier)
						{
							continue;
						}
						FoliageScatterDesc& desc{ descs[inst.type] };
						if (sectorSlot[inst.type] == 0xFFFFFFFFu)
						{
							sectorSlot[inst.type] = static_cast<uint32_t>(desc.placedSectors.size());
							FoliagePlacedSectorGpu entry{ gpuSector };
							entry.firstInstance = static_cast<uint32_t>(desc.placedRecords.size());
							desc.placedSectors.push_back(entry);
						}
						desc.placedRecords.push_back(inst);
						desc.placedSectorIndex.push_back(sectorSlot[inst.type]);
						++desc.placedSectors[sectorSlot[inst.type]].count;
					}
				}
				for (uint32_t t = 0; t < types.size(); ++t)
				{
					binding.types[t].syncedResource = resources[t];
					FoliageScatterDesc& desc{ descs[t] };
					if (resources[t] == nullptr || desc.placedRecords.empty())
					{
						continue;
					}
					fillParams(desc, t);
					binding.types[t].scatter = _foliage.Acquire(_meshletScene, desc);
					_foliage.SetSelected(binding.types[t].scatter, binding.selected);
				}
				binding.syncedProduct = placed;
				binding.syncedTier = tier;
				return ComponentSyncResult::Tracked;
			}

		private:
			void ReleaseScatters(PlacedBindingState& binding)
			{
				for (PlacedTypeBinding& type : binding.types)
				{
					_foliage.Release(_meshletScene, type.scatter);
					type.scatter = FoliageScatterHandle{};
					type.syncedResource = nullptr;
				}
			}

			/** product が引けない: 範囲を返し、前回構築の記録も捨てて Ready/PathRegistered を待つ。 */
			void MarkUnresolved(PlacedBindingState& binding)
			{
				ReleaseScatters(binding);
				binding.syncedProduct = TResourcePtr<ResPlacedInstances>{};
				binding.syncedTier = -1;
				binding.unresolved = true;
				binding.assetsChanged = false;
			}

			[[nodiscard]] static bool IsAffected(const PlacedBindingState& binding, const RenderAssetChange& change) noexcept
			{
				switch (change.kind)
				{
				case RenderAssetChange::Kind::Ready:
					if (change.typeId == ResPlacedInstances::kTypeId) { return binding.placedId == change.id; }
					for (const PlacedTypeBinding& type : binding.types)
					{
						if (change.typeId == ResStaticMesh::kTypeId && type.meshId == change.id) { return true; }
						if (change.typeId == ResMaterial::kTypeId && type.unresolved && ContainsGuid(type.materialIds, change.id)) { return true; }
					}
					return false;
				case RenderAssetChange::Kind::Reloaded:
					if (change.typeId == ResPlacedInstances::kTypeId) { return binding.placedId == change.id; }
					for (const PlacedTypeBinding& type : binding.types)
					{
						if (change.typeId == ResStaticMesh::kTypeId && type.meshId == change.id) { return true; }
						if (change.typeId == ResMaterial::kTypeId && ContainsGuid(type.materialIds, change.id)) { return true; }
					}
					return false;
				case RenderAssetChange::Kind::PathRegistered:
					if (binding.unresolved) { return true; }
					for (const PlacedTypeBinding& type : binding.types)
					{
						if (type.unresolved) { return true; }
					}
					return false;
				}
				return false;
			}

			const RenderBindContext& _context;
			FoliageFeature& _foliage;
			MeshletScene& _meshletScene;
			std::unordered_map<uint64_t, PlacedBindingState> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreatePlacedInstancesRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<PlacedInstancesRenderBinder>(context);
	}
}
