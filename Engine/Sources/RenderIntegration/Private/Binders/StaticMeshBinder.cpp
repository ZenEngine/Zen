#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h> // kTypeId(Ready 通知の型判定。skinned の Ready は無関係)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		/**
		* StaticMeshComponent → MeshFeature(保持 mesh インスタンス)。
		* 参照 Guid → Resource の解決は staleness 規則(常に正本を引く/ホットリロードで差し替え/ロード失敗は
		* keep-old)で、解決結果は component へ書き戻す(=キャッシュ)。未解決は unresolved で Ready を待つ。
		*/
		class StaticMeshRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit StaticMeshRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _meshFeature{ context.scene.GetMeshFeature() }
			{
			}

			~StaticMeshRenderBinder() override
			{
				ReleaseAll();
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return StaticMeshComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, const ChangeKind kind) override
			{
				StaticMeshComponent& component{ *Cast<StaticMeshComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// 姿勢だけの変更(自分の TransformComponent / 親の姿勢 / 親替え)で、描画インスタンスを既に持っていれば
				// SetTransform だけで済ませる(資産の解決・材質の結線・SetMesh を走らせない。ComponentBinding.md R2 / §2.2)。
				// インスタンスが無い(未解決・非表示から戻った直後)ときは通常の経路で作る。参照の差し替え・材質の変更は
				// Fields(セッターの MarkChanged)として来るのでここには入らない。未解決の材質の完成は資産イベント(Structure)が運ぶ。
				if (kind == ChangeKind::Transform)
				{
					if (const auto it{ _bindings.find(componentHandle) }; it != _bindings.end() && it->second.mesh != MeshHandle{})
					{
						_meshFeature.SetTransform(it->second.mesh, state.transform);
						return ComponentSyncResult::Tracked;
					}
				}

				TResourcePtr<ResStaticMesh> mesh{ component.Mesh() };
				bool unresolved{ false };
				if (mesh.GetResourceId().IsValid())
				{
					// SelfOnly: ジオメトリは先行表示する(マテリアル閉包の合流は slot 側が fallback で吸収)。
					TResourcePtr<ResStaticMesh> fresh{
						_context.resources.TryGet<ResStaticMesh>(ResourceId{ mesh.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (fresh && fresh.Get() != mesh.Get())
					{
						const bool firstResolve{ !mesh.IsValid() };
						mesh = std::move(fresh);
						component.SetMesh(mesh);
						// エンティティごとに 1 行 = 大きなマップでは数万行(UeSceneComparison_Findings.md F-018)なので Debug(既定では出さない)。
						ZEN_LOG(LogRenderSceneBinder, Debug,
							u8"StaticMesh を{Action}しました: guid={Guid} defaults={DefaultCount}",
							firstResolve ? u8"解決" : u8"差し替え(reload)", mesh.GetResourceId().ToString().GetData(),
							static_cast<uint32_t>(mesh->DefaultMaterials().size()));
					}
					else if (!fresh)
					{
						unresolved = true; // ロード要求はしない(ルート要求は参照代入の境界)。Ready 通知で解決
					}
				}

				if (!mesh && !mesh.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle()); // 参照なし(guid 未設定/クリア)
					return ComponentSyncResult::NotTracked;
				}

				State& binding{ _bindings[componentHandle] }; // 既存 or 新規
				binding.entityRaw = state.entityRaw;
				binding.meshId = mesh.GetResourceId();

				// 準備済みの GPU 実体を引く。まだなら準備を要求して未解決のまま待つ(準備が終わると Ready の通知で結び直される。§7-6)。
				const StaticMeshRenderResource* resource{ mesh ? _context.bridge.FindOrRequestMesh(*mesh) : nullptr };
				if (resource == nullptr)
				{
					// 未解決(パス未登録/ロード失敗/GPU 生成失敗): 取得済み handle は外して Ready/再登録を待つ。
					_meshFeature.ReleaseMesh(binding.mesh); // 無効は no-op
					binding.mesh = MeshHandle{};
					binding.unresolved = true;
					return ComponentSyncResult::Tracked;
				}

				// slot 数 = submesh の materialSlot 最大+1。
				uint32_t slotCount{ 1 };
				for (const SubMesh& subMesh : resource->SubMeshes())
				{
					slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
				}
				SlotMaterialResolution materials{
					ResolveSlotMaterials(_context, slotCount, component.OverrideMaterials(), mesh->DefaultMaterials()) };
				binding.unresolved = unresolved || materials.unresolved;
				binding.materialIds = std::move(materials.materialIds);

				if (binding.mesh == MeshHandle{})
				{
					binding.mesh = _meshFeature.AcquireMesh(*resource, std::move(materials.slots), state.transform);
					// GPU ピッキング ID を採番して entity と対応づける(PickingPass の結果はこの ID で返る)。
					if (binding.pickingId == 0)
					{
						binding.pickingId = _context.picking.Allocate(state.entityRaw);
					}
					_meshFeature.SetPickingId(binding.mesh, binding.pickingId);
					// Per-Instance Random の種 = entity から(同じ entity は作り直しても同じ値。永続化はレベルの読み順に依存 = MaterialObjectContext.md §3.2)。
					_meshFeature.SetInstanceRandomSeed(binding.mesh, MeshFeature::InstanceRandomSeedFrom(state.entityRaw));
				}
				else
				{
					// 参照差し替え・transform/マテリアル変更の全部を上書きで吸収する(per-entity 再導出)。
					_meshFeature.SetMesh(binding.mesh, *resource, std::move(materials.slots));
					_meshFeature.SetTransform(binding.mesh, state.transform);
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				const auto it{ _bindings.find(componentHandle.serial) };
				if (it == _bindings.end())
				{
					return;
				}
				_meshFeature.ReleaseMesh(it->second.mesh); // 無効ハンドル(未取得)は no-op
				_context.picking.Free(it->second.pickingId);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					_meshFeature.ReleaseMesh(binding.mesh);
					_context.picking.Free(binding.pickingId);
				}
				_bindings.clear();
			}

			void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out) override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					if (IsAffected(binding, change))
					{
						out.push_back(binding.entityRaw);
					}
				}
			}

			void ClearSelection() override
			{
				_meshFeature.ClearSelection();
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_meshFeature.SetSelected(it->second.mesh, selected);
				}
			}

		private:
			struct State final
			{
				MeshHandle mesh{};
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid meshId{};
				std::vector<Guid> materialIds{}; // 上書き列+メッシュ既定列(影響判定用)
			};

			[[nodiscard]] static bool IsAffected(const State& binding, const RenderAssetChange& change) noexcept
			{
				switch (change.kind)
				{
				case RenderAssetChange::Kind::Ready:
					if (change.typeId == ResStaticMesh::kTypeId)
					{
						return binding.meshId == change.id;
					}
					if (change.typeId == ResMaterial::kTypeId)
					{
						// 初回解決待ちの slot を、参照 entity 限定で完成させる(全再同期はストームになる)。
						return binding.unresolved && ContainsGuid(binding.materialIds, change.id);
					}
					return false;
				case RenderAssetChange::Kind::Reloaded:
					if (change.typeId == ResStaticMesh::kTypeId)
					{
						return binding.meshId == change.id;
					}
					if (change.typeId == ResMaterial::kTypeId)
					{
						return ContainsGuid(binding.materialIds, change.id); // 結線(PSO/パラメータ)を引き直す
					}
					return false;
				case RenderAssetChange::Kind::PathRegistered:
					return binding.unresolved; // attach 時に解決できなかった参照の再試行
				}
				return false;
			}

			const RenderBindContext& _context;
			MeshFeature& _meshFeature;
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateStaticMeshRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<StaticMeshRenderBinder>(context);
	}
}
