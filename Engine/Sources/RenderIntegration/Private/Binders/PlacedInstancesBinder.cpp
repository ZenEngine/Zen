#include "BinderCommon.h"
#include <ZnCore/Hal/PlatformInstant.h> // 反映コストの計測(ProceduralLandscape.md §13.17.1)
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/FoliageFeature.h> // FoliageScatterDesc(範囲の宣言の形)
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Components/PlacedInstancesComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResPlacedInstances.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Assets/PlacedSectorDiff.h>             // セクタの同一性と差分(§13.17.1)
#include <ZnEngine/Assets/WorldPlacedGenerationAdoption.h> // 採用判断(描画 + 物理が変わったセクタ一式を準備してから)
#include <ZnRenderer/RenderSceneWriteGate.h>               // 準備(GPU 実体の解決)を同期窓として数える
#include <ZnCore/Math/Hash.h>
#include <ZnCore/Logging/Log.h>
#include <bit>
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
		/** 型(メッシュ)1 つの結線(GPU 実体・スロットのマテリアル・署名)。範囲はセクタごとに持つ(PlacedBindingState::sectors)。 */
		struct PlacedTypeBinding final
		{
			TResourcePtr<ResStaticMesh> mesh{};
			Guid meshId{};
			std::vector<Guid> materialIds{};
			const StaticMeshRenderResource* resource{ nullptr }; // null = 描かない型(メッシュ無し / 未解決)
			std::vector<MeshMaterialBinding> slots{};
			uint64_t signature{ 0 }; // メッシュの資産 ID + 世代 + GPU 実体 + マテリアルの資産 ID と世代(0 = 描かない型)
			bool unresolved{ false };
		};

		/** 変わったセクタの準備(CPU 側。範囲の取得 = GPU への反映は採用後の Sync)。 */
		struct PlacedRenderDelta final
		{
			TResourcePtr<ResPlacedInstances> next{};
			uint32_t generation{ 0 };
			int32_t tier{ -1 };
			const ResPlacedInstances* baseProduct{ nullptr }; // 差分の基準(採用時に変わっていたら作り直す)
			uint32_t baseGeneration{ 0 };
			int32_t baseTier{ -1 };
			std::vector<PlacedTypeBinding> types{};
			std::unordered_map<uint64_t, std::vector<FoliageScatterDesc>> built{}; // 変わったセクタ → 型ごとの元データ(空 = その型は無い)
			std::vector<uint64_t> removed{};
			std::unordered_map<uint64_t, uint64_t> signatures{}; // 新世代の全セクタの署名
			bool unresolved{ false }; // 型のどれかが未解決(メッシュ / マテリアル待ち)
		};

		struct PlacedBindingState final
		{
			std::vector<PlacedTypeBinding> types{};
			std::unordered_map<uint64_t, std::vector<FoliageScatterObjectId>> sectors{}; // セクタ鍵 → 型ごとの範囲(描画物の ID)
			std::unordered_map<uint64_t, uint64_t> sectorSignatures{};                   // セクタ鍵 → 作った時の署名
			uint32_t pickingId{ 0 };
			uint64_t entityRaw{ 0 };
			Guid placedId{};
			bool unresolved{ false }; // product 未ロード / 型が未解決
			bool selected{ false };
			bool assetsChanged{ false }; // 参照アセットの変化で再同期に入った(型の署名を取り直す)
			bool sentImpostor{ false };  // 送った範囲がインスタを持つ前提か(変わると範囲の形が変わる = その場更新できない)
			TResourcePtr<ResPlacedInstances> syncedProduct{}; // 前回反映した product(ピンしてアドレスの再利用を防ぐ)
			uint32_t syncedGeneration{ 0 };
			int32_t syncedTier{ -1 };
			TArray<TResourcePtr<ResMaterial>> noOverrides{};
		};

		/**
		* PlacedInstancesComponent → 植生の範囲(焼き込みモード)。**範囲 = 型 × セクタ**(ProceduralLandscape.md §13.17.1):
		* **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 範囲の宣言・メッシュのキー・外す ID・
		* 選択の変更をコマンドで積むだけ(取る / その場で更新するのは FoliageFeature::SetScatter)。
		* 変わっていないセクタには、元データを載せない「定数だけの更新」を送る。
		* product が変わったら、セクタの署名(結果ハッシュ × 型の署名 × 品質 tier)が変わったセクタの範囲だけを返して取り直す
		* (変わっていないセクタは触らない = 反映コストは変わったセクタの量に比例)。採用判断(WorldPlacedGenerationAdoption)がある World では
		* 変わったセクタの元データを採用前に準備し(PreparePlacedGeneration)、component が新世代を指した Sync で一括して差し替える。
		* 準備待ち・失敗の間は旧配置を描き続ける。品質 tier / essential の間引きはここ(投入前)。
		* World Partition 連動のセクタ常駐・退避は未実装(全セクタ常駐。§13.17.1 で別管理)。
		*/
		class PlacedInstancesRenderBinder final : public IComponentRenderBinder, public IPlacedGenerationConsumer
		{
		public:
			explicit PlacedInstancesRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~PlacedInstancesRenderBinder() override
			{
				if (_adoption != nullptr)
				{
					_adoption->UnregisterConsumer(*this); // 採用判断は描画添付より先に Register = 後に破棄される
				}
				ReleaseAll();
			}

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
				_prepared.erase(it->second.entityRaw);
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
				_prepared.clear();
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
					ForEachScatter(binding, [this](FoliageScatterObjectId& scatter) { PushFoliageScatterSelected(_context, scatter, false); });
				}
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end() && it->second.selected != selected)
				{
					it->second.selected = selected;
					ForEachScatter(it->second,
						[this, selected](FoliageScatterObjectId& scatter) { PushFoliageScatterSelected(_context, scatter, selected); });
				}
			}

			//--- 採用判断の消費者(描画側の準備 = 変わったセクタの元データ。範囲の取得は採用後の Sync)---
			[[nodiscard]] GenerationPrepareState PreparePlacedGeneration(const EntityHandle id, const ResPlacedInstances& next) override
			{
				Entity* entity{ _context.world.GetEntity(id) };
				const PlacedInstancesComponent* component{ entity != nullptr ? entity->FindComponentByType<PlacedInstancesComponent>() : nullptr };
				PlacedBindingState* binding{ FindBinding(static_cast<uint64_t>(id)) };
				if (!next.IsLoaded())
				{
					return GenerationPrepareState::Preparing;
				}
				if (component == nullptr || binding == nullptr)
				{
					return GenerationPrepareState::Ready; // 描画の結線が無い(非表示 / 未同期)= 準備するものが無い(次の Sync で全構築)
				}
				const int32_t tier{ std::clamp(component->QualityTier(), 0, 2) };
				PlacedRenderDelta& delta{ _prepared[binding->entityRaw] };
				const bool same{ delta.next.Get() == &next && delta.generation == next.Generation() && delta.tier == tier
					&& delta.baseProduct == binding->syncedProduct.Get() && delta.baseGeneration == binding->syncedGeneration
					&& delta.baseTier == binding->syncedTier };
				if (same && !delta.unresolved)
				{
					return GenerationPrepareState::Ready; // 冪等(準備済み)
				}
				// GPU 実体の解決(メッシュ / マテリアル)は共有サービスを触る = ゲーム側の同期窓として数える。
				const RenderSceneSyncWindowScope window{};
				BuildDelta(*binding, TResourcePtr<ResPlacedInstances>{ &next }, tier, delta);
				return delta.unresolved ? GenerationPrepareState::Preparing : GenerationPrepareState::Ready;
			}

			void DiscardPlacedGeneration(const EntityHandle id) override
			{
				_prepared.erase(static_cast<uint64_t>(id));
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				EnsureAdoptionRegistered();
				PlacedInstancesComponent& component{ *Cast<PlacedInstancesComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				PlacedBindingState& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				// product の解決。採用判断がある World: component の世代(= 描画と物理が準備を終えて採用した世代)に従うだけ
				// (再ロード待ちでも旧世代を描き続ける)。無い World / 初回: 正本を引いて差し替え(staleness 規則)。
				TResourcePtr<ResPlacedInstances> placed{ component.Placed() };
				if (!placed && !placed.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				binding.placedId = placed.GetResourceId();
				const bool followComponent{ _adoption != nullptr && placed && placed->IsLoaded() };
				if (!followComponent && placed.GetResourceId().IsValid())
				{
					TResourcePtr<ResPlacedInstances> fresh{
						_context.resources.TryGet<ResPlacedInstances>(ResourceId{ placed.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (!fresh)
					{
						// 正本が引けない(採用判断の無い World で再ロード待ち)。component が握る旧世代は描かない = 範囲を返して Ready を待つ。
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
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				const int32_t tier{ std::clamp(component.QualityTier(), 0, 2) };

				// ---- インポスタの有無が変わった: 範囲の形が変わる = 定数だけの更新では済まない。全セクタを取り直す ----
				// (適用側は、元データを載せない更新を取り直せない。形が変わる条件は、ここで先に見て元データごと送り直す。)
				if (!binding.sectors.empty() && binding.sentImpostor != (component.ImpostorDistance() > 0.0f))
				{
					_prepared.erase(binding.entityRaw); // 準備済みの差分は、今の範囲を基準にしている = 使えない
					ReleaseScatters(binding);
					PlacedRenderDelta full{};
					BuildDelta(binding, placed, tier, full);
					ApplyDelta(binding, std::move(full), component, state);
					binding.assetsChanged = false;
					return ComponentSyncResult::Tracked;
				}

				// ---- 採用済みの準備(同じ世代・同じ基準)があれば、それを差し替えるだけ ----
				if (const auto preparedIt{ _prepared.find(binding.entityRaw) }; preparedIt != _prepared.end())
				{
					PlacedRenderDelta& delta{ preparedIt->second };
					if (delta.next.Get() == product && delta.generation == product->Generation() && delta.tier == tier
						&& delta.baseProduct == binding.syncedProduct.Get() && delta.baseGeneration == binding.syncedGeneration
						&& delta.baseTier == binding.syncedTier && !delta.unresolved && PreparedTypesStillCurrent(binding, *product, delta))
					{
						ApplyDelta(binding, std::move(delta), component, state);
						_prepared.erase(preparedIt);
						binding.assetsChanged = false;
						return ComponentSyncResult::Tracked;
					}
					// 準備の後に型の結線が変わった(マテリアルの結線の引き直し = パラメータ位置 / PSO が変わる等)。
					// 古い型の結線のまま差し替えると、次の同期で「型が変わった」と見えて全セクタを取り直す = 捨てて今の結線で差分を作り直す。
					_prepared.erase(preparedIt);
				}

				// ---- 同じ product / tier: 型の署名(メッシュ / マテリアルの世代)が変わっていなければ毎フレーム定数だけその場更新 ----
				const bool sameProduct{ binding.syncedProduct.Get() == product && binding.syncedGeneration == product->Generation()
					&& binding.syncedTier == tier };
				PlacedRenderDelta delta{};
				BuildDelta(binding, placed, tier, delta);
				if (sameProduct && delta.built.empty() && delta.removed.empty())
				{
					binding.types = std::move(delta.types); // 未解決だった型の状態を更新(署名は同じ)
					binding.unresolved = delta.unresolved;
					binding.assetsChanged = false;
					// 範囲の形(メッシュ・スロット結線)は型の署名に入っている = ここへ来るのは形が同じ時だけ(インポスタの有無は上で見た)。
					EmitParams(binding, component, state, nullptr);
					return ComponentSyncResult::Tracked;
				}
				// ---- 採用判断の無い World / 初回 / 型の世代変化: ここで差分を作って差し替える(変わったセクタだけ)----
				ApplyDelta(binding, std::move(delta), component, state);
				binding.assetsChanged = false;
				return ComponentSyncResult::Tracked;
			}

		private:
			template<typename Fn>
			static void ForEachScatter(PlacedBindingState& binding, Fn&& fn)
			{
				for (auto& [key, scatters] : binding.sectors)
				{
					for (FoliageScatterObjectId& scatter : scatters)
					{
						if (scatter.IsValid())
						{
							fn(scatter);
						}
					}
				}
			}

			PlacedBindingState* FindBinding(const uint64_t entityRaw)
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (binding.entityRaw == entityRaw)
					{
						return &binding;
					}
				}
				return nullptr;
			}

			void EnsureAdoptionRegistered()
			{
				if (_adoptionChecked)
				{
					return;
				}
				_adoptionChecked = true;
				_adoption = _context.world.Subsystems().Get<WorldPlacedGenerationAdoption>();
				if (_adoption != nullptr)
				{
					_adoption->RegisterConsumer(*this);
				}
			}

			/** 準備した差分の型の結線が、今の解決結果と同じか(採用時に確かめる。準備から採用までの間にマテリアルの結線が引き直されうる)。 */
			[[nodiscard]] bool PreparedTypesStillCurrent(PlacedBindingState& binding, const ResPlacedInstances& product, const PlacedRenderDelta& delta)
			{
				std::vector<PlacedTypeBinding> current{};
				bool unresolved{ false };
				ResolveTypes(binding, product, current, unresolved);
				if (unresolved || current.size() != delta.types.size())
				{
					return false;
				}
				for (size_t t = 0; t < current.size(); ++t)
				{
					if (current[t].signature != delta.types[t].signature)
					{
						return false;
					}
				}
				return true;
			}

			/** FoliageFeature の SameSlotMaterials が比べる欄のハッシュ(同じなら範囲の形は同じ)。 */
			[[nodiscard]] static uint64_t HashSlotMaterials(const std::vector<MeshMaterialBinding>& slots) noexcept
			{
				const auto handle{ [](const rhi::PipelineHandle h) { return (static_cast<uint64_t>(h.index) << 32) | h.generation; } };
				uint64_t hash{ slots.size() };
				for (const MeshMaterialBinding& slot : slots)
				{
					hash = Hash::Combine64(hash, Hash::Combine64(handle(slot.pipeline), handle(slot.mirroredPipeline)));
					hash = Hash::Combine64(hash, Hash::Combine64(handle(slot.resolvePipeline), handle(slot.visBufferMaskPipeline)));
					hash = Hash::Combine64(hash, Hash::Combine64(handle(slot.shadowPipeline), handle(slot.shadowDistancePipeline)));
					const uint64_t flags{ (slot.masked ? 1u : 0u) | (slot.twoSided ? 2u : 0u) | (slot.usesVertexStage ? 4u : 0u)
						| (slot.rtDefaultMaterialLayout ? 8u : 0u) };
					hash = Hash::Combine64(hash, Hash::Combine64((static_cast<uint64_t>(slot.paramOffset) << 32) | slot.shaderCostDwords, flags));
				}
				return hash;
			}

			/** 型の結線(メッシュ / GPU 実体 / マテリアル)と署名。 */
			void ResolveTypes(PlacedBindingState& binding, const ResPlacedInstances& product, std::vector<PlacedTypeBinding>& out, bool& unresolved)
			{
				const Span<const PlacementTypeRecord> types{ product.Types() };
				out.assign(types.size(), PlacedTypeBinding{});
				unresolved = false;
				for (uint32_t t = 0; t < types.size(); ++t)
				{
					PlacedTypeBinding& type{ out[t] };
					type.meshId = types[t].meshGuid;
					if (!type.meshId.IsValid())
					{
						continue;
					}
					TResourcePtr<ResStaticMesh> mesh{ _context.resources.TryGet<ResStaticMesh>(ResourceId{ type.meshId }, LoadPolicy::SelfOnly) };
					if (!mesh)
					{
						// 正本が引けない(再インポートで旧世代が detach 済み等)。旧参照から GPU 実体を引かない
						// (切り離された ResStaticMesh のブリッジ実体は破棄済みの可能性がある)= この型は Ready まで描かない。
						type.unresolved = true;
						unresolved = true;
						continue;
					}
					type.mesh = std::move(mesh);
					const StaticMeshRenderResource* resource{ _context.bridge.ResolveMesh(*type.mesh) };
					if (resource == nullptr)
					{
						type.unresolved = true;
						unresolved = true;
						continue;
					}
					uint32_t slotCount{ 1 };
					for (const SubMesh& subMesh : resource->SubMeshes())
					{
						slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
					}
					SlotMaterialResolution materials{ ResolveSlotMaterials(_context, slotCount, binding.noOverrides, type.mesh->DefaultMaterials()) };
					type.unresolved = materials.unresolved;
					unresolved = unresolved || materials.unresolved;
					type.materialIds = std::move(materials.materialIds);
					type.slots = std::move(materials.slots);
					type.resource = resource;
					// 署名 = メッシュの資産 ID + **世代**(同じ ID のまま読み直された場合も拾う)+ GPU 実体 + マテリアルの資産 ID と世代。
					uint64_t signature{ Hash::Combine64(Hash::Combine64(type.meshId.low, type.meshId.high),
						Hash::Combine64(type.mesh->Generation(), reinterpret_cast<uintptr_t>(resource))) };
					for (const Guid& materialId : type.materialIds)
					{
						const TResourcePtr<ResMaterial> material{ _context.resources.TryGet<ResMaterial>(ResourceId{ materialId }, LoadPolicy::SelfOnly) };
						signature = Hash::Combine64(signature, Hash::Combine64(Hash::Combine64(materialId.low, materialId.high),
							material ? material->Generation() : 0xFFFFFFFFull));
					}
					// 解決済みスロット(PSO / パラメータ位置)。資産の世代が同じでもマテリアルの cook 完了などで変わる =
					// 範囲の形が変わる(その場更新できない)ので、署名に入れて差分の経路(その型を含むセクタだけ)で取り直す。
					signature = Hash::Combine64(signature, HashSlotMaterials(type.slots));
					type.signature = Hash::Combine64(signature, type.unresolved ? 1u : 0u);
				}
			}

			/** base(今の結線)→ next の差分を作る: 型の解決・全セクタの署名・変わったセクタの元データ(型ごと)。 */
			void BuildDelta(PlacedBindingState& binding, const TResourcePtr<ResPlacedInstances>& next, const int32_t tier, PlacedRenderDelta& out)
			{
				out = PlacedRenderDelta{};
				out.next = next;
				out.tier = tier;
				out.baseProduct = binding.syncedProduct.Get();
				out.baseGeneration = binding.syncedGeneration;
				out.baseTier = binding.syncedTier;
				const ResPlacedInstances& product{ *next };
				out.generation = product.Generation();
				ResolveTypes(binding, product, out.types, out.unresolved);
				std::vector<uint64_t> typeSignatures(out.types.size(), 0);
				uint64_t drawableMask{ 0 };
				for (uint32_t t = 0; t < out.types.size(); ++t)
				{
					if (out.types[t].resource != nullptr)
					{
						typeSignatures[t] = out.types[t].signature;
						drawableMask |= PlacedTypeBit(t);
					}
				}
				const PlacementProduct& root{ *product.Product() };
				const uint64_t salt{ Hash::Combine64(static_cast<uint64_t>(tier), std::bit_cast<uint32_t>(root.sectorSize)) };
				const Span<const PlacementSectorRecord> sectors{ product.Sectors() };
				std::unordered_map<uint64_t, uint32_t> sectorIndexOf{};
				for (uint32_t s = 0; s < sectors.size(); ++s)
				{
					const uint64_t mask{ product.SectorTypeMask(s) & drawableMask };
					if (sectors[s].instanceCount == 0 || mask == 0)
					{
						continue;
					}
					const uint64_t key{ PlacedSectorKey(sectors[s].sectorX, sectors[s].sectorZ) };
					out.signatures[key] = PlacedSectorSignatureOf(product.SectorResultHash(s), mask, salt,
						Span<const uint64_t>{ typeSignatures.data(), typeSignatures.size() });
					sectorIndexOf[key] = s;
				}
				const PlacedSectorDelta delta{ DiffPlacedSectors(binding.sectorSignatures, out.signatures) };
				out.removed = delta.removed;
				std::vector<PlacedInstanceProduct> sectorInstances{};
				for (const uint64_t key : delta.changed)
				{
					const uint32_t s{ sectorIndexOf[key] };
					const PlacementSectorRecord& sector{ sectors[s] };
					std::vector<FoliageScatterDesc> descs(out.types.size());
					if (product.ReadSectorInstances(s, sectorInstances))
					{
						FoliagePlacedSectorGpu gpuSector{};
						gpuSector.baseX = static_cast<float>(sector.sectorX) * root.sectorSize;
						gpuSector.baseZ = static_cast<float>(sector.sectorZ) * root.sectorSize;
						gpuSector.minY = sector.minY;
						gpuSector.rangeY = sector.rangeY;
						for (const PlacedInstanceProduct& inst : sectorInstances)
						{
							if (inst.type >= out.types.size() || out.types[inst.type].resource == nullptr)
							{
								continue;
							}
							const bool essential{ (inst.flags & kPlacedFlagEssential) != 0 };
							if (!essential && static_cast<int32_t>(inst.flags & kPlacedFlagQualityMask) > tier)
							{
								continue;
							}
							FoliageScatterDesc& desc{ descs[inst.type] };
							if (desc.placedSectors.empty())
							{
								desc.placedSectors.push_back(gpuSector); // 1 範囲 = 1 セクタ(セクタ表は 1 行)
							}
							desc.placedRecords.push_back(inst);
							desc.placedSectorIndex.push_back(0);
							++desc.placedSectors[0].count;
						}
					}
					out.built.emplace(key, std::move(descs));
				}
			}

			/** 毎フレーム定数(entity の平行移動・フェード・インポスタ距離)。 */
			void FillParams(FoliageScatterDesc& desc, const PlacedTypeBinding& type, const PlacementProduct& root,
				const PlacedInstancesComponent& component, const EntityRenderState& state, const uint32_t pickingId) const
			{
				// desc.mesh は入れない(メッシュはキーで送る = MeshKeyOf)。
				desc.slotMaterials = type.slots;
				desc.center = state.translation;
				desc.placedOrigin = Vector3f{ root.originX + state.translation.GetX(), root.originY + state.translation.GetY(), root.originZ + state.translation.GetZ() };
				desc.placedSectorSize = root.sectorSize;
				desc.cullDistance = component.CullDistance();
				desc.fadeWidth = component.FadeWidth();
				desc.impostorDistance = component.ImpostorDistance();
				desc.impostorFadeWidth = component.ImpostorFadeWidth();
				desc.maxInstances = 0;
				desc.pickingId = pickingId;
			}

			/** 型のメッシュ(準備済み)のキー。 */
			[[nodiscard]] static RenderAssetKey MeshKeyOf(const PlacedTypeBinding& type)
			{
				return RenderAssetKey{ type.mesh->SourceGuid(), type.mesh->Generation() };
			}

			/** 準備済み / その場で作った差分を差し替える: 変わった / 無くなったセクタの範囲だけ返して取り直す。 */
			void ApplyDelta(PlacedBindingState& binding, PlacedRenderDelta&& delta, const PlacedInstancesComponent& component, const EntityRenderState& state)
			{
				const PlatformInstant start{ PlatformInstant::Now() };
				uint32_t released{ 0 }, acquired{ 0 }, records{ 0 };
				const auto releaseSector{ [&](const uint64_t key) {
					if (const auto it{ binding.sectors.find(key) }; it != binding.sectors.end())
					{
						for (FoliageScatterObjectId& scatter : it->second)
						{
							if (scatter.IsValid())
							{
								ReleaseFoliageScatter(_context, scatter);
								++released;
							}
						}
						binding.sectors.erase(it);
					}
				} };
				for (const uint64_t key : delta.removed)
				{
					releaseSector(key);
				}
				const PlacementProduct& root{ *delta.next->Product() };
				for (auto& [key, descs] : delta.built)
				{
					releaseSector(key);
					std::vector<FoliageScatterObjectId> scatters(descs.size());
					for (uint32_t t = 0; t < descs.size(); ++t)
					{
						FoliageScatterDesc& desc{ descs[t] };
						if (desc.placedRecords.empty() || t >= delta.types.size() || delta.types[t].resource == nullptr)
						{
							continue;
						}
						records += static_cast<uint32_t>(desc.placedRecords.size());
						FillParams(desc, delta.types[t], root, component, state, binding.pickingId);
						scatters[t] = _context.objectIds.foliageScatters.Allocate();
						FoliageScatterState scatterState{};
						scatterState.object = scatters[t];
						scatterState.mesh = MeshKeyOf(delta.types[t]);
						scatterState.desc = std::move(desc); // 元データ(レコード列)ごと渡す
						PushFoliageScatter(_context, std::move(scatterState));
						if (binding.selected)
						{
							PushFoliageScatterSelected(_context, scatters[t], true); // 作るコマンドの後に、選択を付ける
						}
						++acquired;
					}
					binding.sectors.insert_or_assign(key, std::move(scatters));
				}
				binding.types = std::move(delta.types);
				binding.sectorSignatures = std::move(delta.signatures);
				binding.syncedProduct = delta.next;
				binding.syncedGeneration = delta.generation;
				binding.syncedTier = delta.tier;
				binding.unresolved = delta.unresolved;
				binding.sentImpostor = component.ImpostorDistance() > 0.0f;
				// 平行移動などは変わっていないセクタにも効く(定数だけの更新。今取り直したセクタは、もう今の値で送ってある)。
				EmitParams(binding, component, state, &delta.built);
				size_t total{ 0 };
				ForEachScatter(binding, [&total](FoliageScatterObjectId&) { ++total; });
				ZEN_LOG(LogRenderSceneBinder, Info,
					u8"[PlacedMeasure] render commit 変更セクタ={Changed} 削除セクタ={Removed} 返却範囲={Released} 取得範囲={Acquired} レコード={Records} 総範囲={Total} {Ms}ms",
					static_cast<uint32_t>(delta.built.size()), static_cast<uint32_t>(delta.removed.size()), released, acquired, records,
					static_cast<uint32_t>(total), start.ElapsedAsSeconds() * 1000.0);
			}

			/**
			* 範囲の毎フレーム定数(平行移動・フェード・インポスタ距離)だけの更新を積む(元データは載せない = 適用側は範囲も元バッファも
			* 取り直さない)。skip のセクタ(今の同期で取り直した物)は飛ばす。
			* 約束: 範囲の形(メッシュ・スロット結線・インポスタの有無)が前に送った時と同じ時だけ呼ぶ(適用側は取り直せない)。
			*/
			void EmitParams(PlacedBindingState& binding, const PlacedInstancesComponent& component, const EntityRenderState& state,
				const std::unordered_map<uint64_t, std::vector<FoliageScatterDesc>>* const skip)
			{
				if (!binding.syncedProduct)
				{
					return;
				}
				const PlacementProduct& root{ *binding.syncedProduct->Product() };
				for (auto& [key, scatters] : binding.sectors)
				{
					if (skip != nullptr && skip->contains(key))
					{
						continue;
					}
					for (uint32_t t = 0; t < scatters.size() && t < binding.types.size(); ++t)
					{
						if (!scatters[t].IsValid() || binding.types[t].resource == nullptr)
						{
							continue;
						}
						FoliageScatterState scatterState{};
						scatterState.object = scatters[t];
						scatterState.mesh = MeshKeyOf(binding.types[t]);
						scatterState.sourceUnchanged = true;
						FillParams(scatterState.desc, binding.types[t], root, component, state, binding.pickingId);
						PushFoliageScatter(_context, std::move(scatterState));
					}
				}
			}

			void ReleaseScatters(PlacedBindingState& binding)
			{
				ForEachScatter(binding, [this](FoliageScatterObjectId& scatter)
				{
					ReleaseFoliageScatter(_context, scatter);
				});
				binding.sectors.clear();
				binding.sectorSignatures.clear();
			}

			/** product が引けない: 範囲を返し、前回構築の記録も捨てて Ready/PathRegistered を待つ。 */
			void MarkUnresolved(PlacedBindingState& binding)
			{
				ReleaseScatters(binding);
				binding.syncedProduct = TResourcePtr<ResPlacedInstances>{};
				binding.syncedGeneration = 0;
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
			std::unordered_map<uint64_t, PlacedBindingState> _bindings{};
			std::unordered_map<uint64_t, PlacedRenderDelta> _prepared{}; // entity raw → 採用待ちの準備
			WorldPlacedGenerationAdoption* _adoption{ nullptr };         // 非所有(無ければ null = 正本へ自分で切り替える)
			bool _adoptionChecked{ false };
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreatePlacedInstancesRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<PlacedInstancesRenderBinder>(context);
	}
}
