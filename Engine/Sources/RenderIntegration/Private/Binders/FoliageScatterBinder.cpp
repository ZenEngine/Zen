#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/FoliageFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnRenderer/TerrainRenderResource.h>
#include <ZnEngine/Components/FoliageScatterComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnEngine/Components/TerrainComponent.h>
#include <ZnEngine/Foliage/FoliageScatter.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResTerrain.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cfloat>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		/** 散布/ペイントの共通状態(component 1 個 = GPU 範囲 1 つ)。 */
		struct FoliageBindingState final
		{
			FoliageScatterHandle scatter{};
			uint32_t pickingId{ 0 };
			bool unresolved{ false };
			bool usesTerrain{ false };
			bool selected{ false };
			bool assetsChanged{ false }; // 参照アセットの変化で再同期に入った(その場更新をせず取り直す)
			uint64_t entityRaw{ 0 };
			Guid meshId{};
			Guid terrainId{};
			Guid densityId{};
			std::vector<Guid> materialIds{};
			TArray<TResourcePtr<ResMaterial>> noOverrides{}; // ResolveSlotMaterials の非 const 引数(上書きなし)
			TerrainGenerationRef terrainHold{}; // WorldData テーブルを CS 定数へ写した世代の保持(ResourceGenerationSwap.md §2.6)
		};

		/**
		* 共通部: メッシュ/マテリアル結線の解決、地形の高さ場焼き、影響判定。散布(ハッシュ生成)と
		* ペイント(元バッファ)の 2 binder が共有する。
		*/
		class FoliageBinderBase : public IComponentRenderBinder
		{
		public:
			explicit FoliageBinderBase(const RenderBindContext& context)
				: _context{ context }
				, _foliage{ context.scene.GetFoliageFeature() }
				, _meshletScene{ context.scene.GetMeshletScene() }
			{
			}

			~FoliageBinderBase() override
			{
				ReleaseAll();
			}

			void Release(const ComponentHandle componentHandle) override
			{
				const auto it{ _bindings.find(componentHandle.serial) };
				if (it == _bindings.end())
				{
					return;
				}
				_foliage.Release(_meshletScene, it->second.scatter);
				_context.picking.Free(it->second.pickingId);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					_foliage.Release(_meshletScene, binding.scatter);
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
					_foliage.SetSelected(binding.scatter, false);
				}
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					it->second.selected = selected;
					_foliage.SetSelected(it->second.scatter, selected);
				}
			}

		protected:
			/**
			* desc で散布を upsert する。形が同じ(FoliageFeature::TryUpdateInPlace が成立)なら範囲を取り直さず定数だけ
			* 差し替える = transform 変化(gizmo ドラッグ/親の移動で子孫が毎フレーム再同期)で Release → Acquire を繰り返さない。
			* 参照アセットの変化で入った同期は常に取り直す。
			*/
			void UpsertScatter(FoliageBindingState& binding, const FoliageScatterDesc& desc)
			{
				const bool assetsChanged{ binding.assetsChanged };
				binding.assetsChanged = false;
				if (!assetsChanged && binding.scatter.IsValid() && _foliage.TryUpdateInPlace(binding.scatter, desc, false))
				{
					return;
				}
				_foliage.Release(_meshletScene, binding.scatter);
				binding.scatter = _foliage.Acquire(_meshletScene, desc);
				_foliage.SetSelected(binding.scatter, binding.selected);
			}

			/** 範囲を返す(未解決で Ready 待ちに入るとき)。 */
			void ReleaseScatter(FoliageBindingState& binding)
			{
				_foliage.Release(_meshletScene, binding.scatter);
				binding.scatter = FoliageScatterHandle{};
				binding.assetsChanged = false;
			}

			/**
			* メッシュ参照の解決(staleness 規則 = 正本を引く/差し替え/未解決は Ready 待ち)と slot 結線。
			* 戻り値 false = 参照なし(NotTracked)。resource==nullptr = 未解決(Tracked のまま待つ)。
			*/
			bool ResolveMeshAndMaterials(TResourcePtr<ResStaticMesh>& mesh, FoliageBindingState& binding,
				const StaticMeshRenderResource*& outResource, std::vector<MeshMaterialBinding>& outSlots)
			{
				outResource = nullptr;
				if (!mesh && !mesh.GetResourceId().IsValid())
				{
					return false;
				}
				binding.meshId = mesh.GetResourceId();
				if (mesh.GetResourceId().IsValid())
				{
					TResourcePtr<ResStaticMesh> fresh{
						_context.resources.TryGet<ResStaticMesh>(ResourceId{ mesh.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (!fresh)
					{
						// 正本が引けない(再インポートで旧世代が detach 済み等)。手元の旧参照から GPU 実体を引かない
						// (切り離された ResStaticMesh のブリッジ実体は破棄済みの可能性がある)= Ready まで描かない。
						binding.unresolved = true;
						return true;
					}
					if (fresh.Get() != mesh.Get())
					{
						mesh = std::move(fresh);
					}
				}
				const StaticMeshRenderResource* resource{ mesh ? _context.bridge.ResolveMesh(*mesh) : nullptr };
				if (resource == nullptr)
				{
					binding.unresolved = true;
					return true;
				}
				uint32_t slotCount{ 1 };
				for (const SubMesh& subMesh : resource->SubMeshes())
				{
					slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
				}
				SlotMaterialResolution materials{
					ResolveSlotMaterials(_context, slotCount, binding.noOverrides, mesh->DefaultMaterials()) };
				binding.unresolved = materials.unresolved;
				binding.materialIds = std::move(materials.materialIds);
				outSlots = std::move(materials.slots);
				outResource = resource;
				return true;
			}

			/** World 内の最初のロード済み TerrainComponent(高さの真実)。無ければ null。 */
			[[nodiscard]] const ResTerrain* FindTerrain(Guid& outTerrainId, Vector3f& outTranslation)
			{
				for (Entity& entity : _context.world.Entities())
				{
					const TerrainComponent* terrainComponent{ entity.FindComponentByType<TerrainComponent>() };
					if (terrainComponent == nullptr || !terrainComponent->Terrain().GetResourceId().IsValid())
					{
						continue;
					}
					outTerrainId = terrainComponent->Terrain().GetResourceId();
					const ResTerrain* terrain{ terrainComponent->Terrain().Get() };
					if (terrain == nullptr || !terrain->IsLoaded())
					{
						const TResourcePtr<ResTerrain> fresh{
							_context.resources.TryGet<ResTerrain>(ResourceId{ outTerrainId }, LoadPolicy::SelfOnly) };
						terrain = fresh ? fresh.Get() : nullptr;
						if (terrain == nullptr || !terrain->IsLoaded())
						{
							return nullptr;
						}
					}
					outTranslation = ComputeWorldTransform(_context.world, entity.GetId()).translation;
					return terrain;
				}
				return nullptr;
			}

			/**
			* 接地の高さ場 = 地形の WorldData 参照(ProceduralLandscape.md §4 L0)。GPU 実体(全ノード常駐の R16)を
			* bridge から引き、entity の平行移動を origin/heightOffset に足して CS へ渡す。R32F の焼き込みは廃止。
			* 未解決(GPU 実体がまだ無い)なら false。
			*/
			[[nodiscard]] bool BindWorldData(const ResTerrain& terrain, const Vector3f& terrainTranslation, FoliageScatterDesc& desc,
				TerrainGenerationRef& outHold)
			{
				const TerrainRenderResource* resource{ _context.bridge.ResolveTerrain(terrain) };
				if (resource == nullptr || !resource->WorldData().IsValid())
				{
					outHold.Reset();
					return false;
				}
				outHold = _context.bridge.HoldTerrain(*resource);
				desc.worldData = resource->WorldData();
				desc.worldData.originX += terrainTranslation.GetX();
				desc.worldData.originZ += terrainTranslation.GetZ();
				desc.worldData.heightOffset += terrainTranslation.GetY();
				return true;
			}

			[[nodiscard]] static bool IsAffected(const FoliageBindingState& binding, const RenderAssetChange& change) noexcept
			{
				switch (change.kind)
				{
				case RenderAssetChange::Kind::Ready:
					if (change.typeId == ResStaticMesh::kTypeId) { return binding.meshId == change.id; }
					if (change.typeId == ResMaterial::kTypeId) { return binding.unresolved && ContainsGuid(binding.materialIds, change.id); }
					if (change.typeId == ResTerrain::kTypeId) { return binding.usesTerrain; }
					if (change.typeId == ResTexture::kTypeId) { return binding.unresolved && binding.densityId == change.id; }
					return false;
				case RenderAssetChange::Kind::Reloaded:
					if (change.typeId == ResStaticMesh::kTypeId) { return binding.meshId == change.id; }
					if (change.typeId == ResMaterial::kTypeId) { return ContainsGuid(binding.materialIds, change.id); }
					if (change.typeId == ResTerrain::kTypeId) { return binding.usesTerrain && binding.terrainId == change.id; }
					if (change.typeId == ResTexture::kTypeId) { return binding.densityId == change.id; }
					return false;
				case RenderAssetChange::Kind::PathRegistered:
					return binding.unresolved;
				}
				return false;
			}

			const RenderBindContext& _context;
			FoliageFeature& _foliage;
			MeshletScene& _meshletScene;
			std::unordered_map<uint64_t, FoliageBindingState> _bindings{};
		};

		/**
		* FoliageScatterComponent → FoliageFeature(GPU 生成。Foliage.md M7 第 2 版)。
		* component 1 個 = MeshletScene のスロット範囲 1 つ。CPU には木が 1 本も存在しない: 結線層は
		* 「メッシュ/マテリアル結線 + 散布パラメータ + 高さ場(地形を焼いた R32F)+ 密度マップ SRV」を feature へ
		* 渡すだけで、位置は毎フレーム compute が決める。地形は World 内の最初の TerrainComponent が真実。
		*/
		class FoliageScatterRenderBinder final : public FoliageBinderBase
		{
		public:
			using FoliageBinderBase::FoliageBinderBase;

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return FoliageScatterComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				FoliageScatterComponent& component{ *Cast<FoliageScatterComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				FoliageBindingState& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				TResourcePtr<ResStaticMesh> mesh{ component.Mesh() };
				const StaticMeshRenderResource* resource{ nullptr };
				std::vector<MeshMaterialBinding> slots{};
				if (!ResolveMeshAndMaterials(mesh, binding, resource, slots))
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				if (mesh.Get() != component.Mesh().Get())
				{
					component.SetMesh(mesh);
				}
				if (resource == nullptr)
				{
					ReleaseScatter(binding);
					return ComponentSyncResult::Tracked;
				}

				FoliageScatterDesc desc{};
				desc.mesh = resource;
				desc.slotMaterials = std::move(slots);
				desc.center = state.translation;
				desc.radius = component.Radius();
				desc.density = component.Density();
				desc.seed = static_cast<uint32_t>(component.Seed());
				desc.minScale = component.MinScale();
				desc.maxScale = component.MaxScale();
				desc.randomYaw = component.RandomYaw();
				desc.slopeLimitDegrees = component.SlopeLimitDegrees();
				desc.sinkDepth = component.SinkDepth();
				desc.maxInstances = static_cast<uint32_t>(component.MaxInstances() > 0 ? component.MaxInstances() : 0);
				desc.cullDistance = component.CullDistance();
				desc.fadeWidth = component.FadeWidth();
				desc.generationRadius = component.GenerationRadius();
				desc.windStrengthScale = component.WindStrengthScale();
				desc.windSpeedScale = component.WindSpeedScale();
				desc.impostorDistance = component.ImpostorDistance();
				desc.impostorFadeWidth = component.ImpostorFadeWidth();
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				desc.pickingId = binding.pickingId;

				// 密度マップ(任意)。未解決なら一様のまま置き、Ready で再同期する。
				binding.densityId = Guid{};
				TResourcePtr<ResTexture> densityMap{ component.DensityMap() };
				if (densityMap.GetResourceId().IsValid())
				{
					binding.densityId = densityMap.GetResourceId();
					TResourcePtr<ResTexture> fresh{
						_context.resources.TryGet<ResTexture>(ResourceId{ densityMap.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (fresh && fresh.Get() != densityMap.Get())
					{
						densityMap = std::move(fresh);
						component.SetDensityMap(densityMap);
					}
					if (densityMap)
					{
						const uint32_t srv{ _context.bridge.ResolveTexture(*densityMap) };
						if (srv != rhi::InvalidBindlessIndex)
						{
							desc.densitySrv = srv;
							desc.densityWidth = densityMap->Width();
							desc.densityHeight = densityMap->Height();
						}
						else
						{
							binding.unresolved = true;
						}
					}
					else
					{
						binding.unresolved = true;
					}
				}

				// 高さ場: 地形(World 内の最初の TerrainComponent)の WorldData(GPU 常駐ノード)を参照で渡す。
				binding.terrainId = Guid{};
				binding.usesTerrain = component.AlignToTerrain();
				if (component.AlignToTerrain())
				{
					Vector3f terrainTranslation{ 0.0f, 0.0f, 0.0f };
					const ResTerrain* terrain{ FindTerrain(binding.terrainId, terrainTranslation) };
					if (terrain == nullptr || !BindWorldData(*terrain, terrainTranslation, desc, binding.terrainHold))
					{
						binding.unresolved = true; // 地形が後から来たら Ready で再同期して接地し直す
					}
				}

				UpsertScatter(binding, desc);
				return ComponentSyncResult::Tracked;
			}
		};

		/**
		* FoliagePaintedComponent → FoliageFeature(元バッファモード)。保存されたインスタンス列をそのまま
		* GPU 範囲へ流し込む(= ペイント植生のストリーミング先は散布と同じ経路)。
		*/
		class FoliagePaintedRenderBinder final : public FoliageBinderBase
		{
		public:
			using FoliageBinderBase::FoliageBinderBase;

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return FoliagePaintedComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				FoliagePaintedComponent& component{ *Cast<FoliagePaintedComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				FoliageBindingState& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;

				TResourcePtr<ResStaticMesh> mesh{ component.Mesh() };
				const StaticMeshRenderResource* resource{ nullptr };
				std::vector<MeshMaterialBinding> slots{};
				if (!ResolveMeshAndMaterials(mesh, binding, resource, slots) || component.InstanceCount() == 0)
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}
				if (mesh.Get() != component.Mesh().Get())
				{
					component.SetMesh(mesh);
				}
				if (resource == nullptr)
				{
					ReleaseScatter(binding);
					return ComponentSyncResult::Tracked;
				}

				FoliageScatterDesc desc{};
				desc.mesh = resource;
				desc.slotMaterials = std::move(slots);
				desc.center = state.translation;
				desc.cullDistance = component.CullDistance();
				desc.fadeWidth = component.FadeWidth();
				desc.windStrengthScale = component.WindStrengthScale();
				desc.windSpeedScale = component.WindSpeedScale();
				desc.impostorDistance = component.ImpostorDistance();
				desc.impostorFadeWidth = component.ImpostorFadeWidth();
				desc.maxInstances = 0; // 上限なし(保存された列をそのまま)
				// 傾斜に沿う向き(§13.9): 地形の WorldData(法線)を参照で渡す。地形が無ければ +Y のまま。
				desc.alignToNormal = std::clamp(component.AlignToSlope(), 0.0f, 1.0f);
				binding.terrainId = Guid{};
				binding.usesTerrain = desc.alignToNormal > 0.0f;
				if (binding.usesTerrain)
				{
					Vector3f terrainTranslation{ 0.0f, 0.0f, 0.0f };
					const ResTerrain* terrain{ FindTerrain(binding.terrainId, terrainTranslation) };
					if (terrain == nullptr || !BindWorldData(*terrain, terrainTranslation, desc, binding.terrainHold))
					{
						binding.unresolved = true; // 地形が後から来たら Ready で再同期
					}
				}
				const TArray<float>& data{ component.InstanceData() };
				const int32_t count{ component.InstanceCount() };
				desc.instanceData.reserve(static_cast<size_t>(count) * 5u);
				for (int32_t i = 0; i < count * 5; ++i)
				{
					desc.instanceData.push_back(data[i]);
				}
				if (binding.pickingId == 0)
				{
					binding.pickingId = _context.picking.Allocate(state.entityRaw);
				}
				desc.pickingId = binding.pickingId;

				UpsertScatter(binding, desc);
				return ComponentSyncResult::Tracked;
			}
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateFoliageScatterRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<FoliageScatterRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateFoliagePaintedRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<FoliagePaintedRenderBinder>(context);
	}
}
