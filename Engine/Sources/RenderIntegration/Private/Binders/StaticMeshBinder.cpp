#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/StaticMeshRenderResource.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h> // kTypeId(Ready 通知の型判定。skinned の Ready は無関係)
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <unordered_map>
#include <utility>
#include <vector>

namespace zen
{
	namespace
	{
		/**
		* StaticMeshComponent → 描画シーンの静的メッシュ(コマンド。Docs/Design/RenderThread_WorldPartition_FastGeo_Review.md §7-6 / §7-7)。
		* **feature を呼ばない**: 同期点では、MeshFeature のメソッド(SetStaticMesh / SetStaticMeshTransform / RemoveStaticMesh /
		* SetStaticMeshSelected)と値(資産のキー・材質の結線・姿勢)のコマンドを積むだけ。描画シーンへ書くのは適用側(MeshFeature)。
		* 持つのは RenderObjectId と、送った世代の資産のピン。
		*
		* 資産の扱い:
		*  - 参照 Guid → Resource の解決は staleness 規則(常に正本を引く / 再読み込みで差し替え)で、解決結果は component へ書き戻す。
		*  - 状態に載せるのは **GPU への準備が済んだ資産だけ**(bridge.FindOrRequestMesh)。まだなら未解決のまま待つ
		*    (資産の Ready / 描画の準備ができた通知で結び直される)。
		*  - **送った世代の資産をピンで持つ**(boundMesh)。GPU 実体の寿命はその世代の資産の寿命に合わせてあるので、
		*    差し替え / 取り外しの状態を送るまで、描いている GPU 実体が消えない。
		*  - 同じ資産の新しい世代を待っている間(再読み込み)は、今の表示を保つ(古い世代のまま描く)。別の資産へ指し替えた時は外す。
		*/
		class StaticMeshRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit StaticMeshRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~StaticMeshRenderBinder() override
			{
				ReleaseAll(); // 外すコマンドを積むだけ(適用は core の dtor / Reset の ApplyPendingCommands)
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return StaticMeshComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, const ChangeKind kind) override
			{
				StaticMeshComponent& component{ *Cast<StaticMeshComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// 姿勢だけの変更(自分の TransformComponent / 親の姿勢 / 親替え)で、描画物を既に持っていれば
				// 姿勢の更新だけを積む(資産の解決・材質の結線・メッシュの差し替えを走らせない。ComponentBinding.md R2 / §2.2)。
				// 描画物が無い(未解決・非表示から戻った直後)ときは通常の経路で作る。参照の差し替え・材質の変更は
				// Fields(セッターの MarkChanged)として来るのでここには入らない。未解決の材質の完成は資産イベント(Structure)が運ぶ。
				if (kind == ChangeKind::Transform)
				{
					if (const auto it{ _bindings.find(componentHandle) }; it != _bindings.end() && it->second.object.IsValid())
					{
						PushTransform(it->second.object, state.transform);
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

				// 準備済みの GPU 実体があるか。まだなら準備を要求して未解決のまま待つ(準備が終わると Ready の通知で結び直される。§7-6)。
				const StaticMeshRenderResource* resource{ mesh ? _context.bridge.FindOrRequestMesh(*mesh) : nullptr };
				if (resource == nullptr)
				{
					binding.unresolved = true;
					if (binding.object.IsValid() && binding.boundMesh.GetResourceId() == binding.meshId)
					{
						// 同じ資産の、まだ使えない世代を待っている(再読み込みで新しい世代を読み込み中 / 準備中)。今の表示を保つ:
						// 描いているのは boundMesh の世代で、ピンが GPU 実体を生かしている。姿勢だけは追従させる。
						PushTransform(binding.object, state.transform);
					}
					else
					{
						// 別の資産へ指し替えた / 最初から未解決(パス未登録・ロード待ち・準備待ち・失敗): 描画物を外して待つ。
						ReleaseObject(binding);
					}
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
				if (materials.pipelinesPending)
				{
					// マテリアルの PSO を待っている: 既定のマテリアルで一瞬出さない。まだ無い描画物は作らず、ある描画物は今の状態を保つ
					// (姿勢だけ追従)。揃うと Ready の通知で結び直される(binding.unresolved と materialIds が、その通知を拾う)。
					if (binding.object.IsValid())
					{
						PushTransform(binding.object, state.transform);
					}
					return ComponentSyncResult::Tracked;
				}

				const bool created{ !binding.object.IsValid() };
				if (created)
				{
					binding.object = _context.objectIds.staticMeshes.Allocate();
					// GPU ピッキング ID を採番して entity と対応づける(PickingPass の結果はこの ID で返る)。
					if (binding.pickingId == 0)
					{
						binding.pickingId = _context.picking.Allocate(state.entityRaw);
					}
				}
				// 今の状態を丸ごと積む(適用側は「無ければ作り、あれば置き換える」。参照の差し替え・姿勢・材質の変更を全部吸収する)。
				// Per-Instance Random の種 = entity から(同じ entity は作り直しても同じ値。永続化はレベルの読み順に依存 = MaterialObjectContext.md §3.2)。
				_context.commands.Push<u8"StaticMesh.Set">(&MeshFeature::SetStaticMesh, binding.object,
					RenderAssetKey{ mesh->SourceGuid(), mesh->Generation() }, std::move(materials.slots), state.transform,
					binding.pickingId, MeshFeature::InstanceRandomSeedFrom(state.entityRaw));
				binding.boundMesh = mesh; // 送った世代を生かす(前の世代のピンはここで外れる = 差し替えの状態を送った後)
				if (created && IsSelected(componentHandle))
				{
					PushSelected(binding.object, true); // 選択中の component の描画物を作り直した: 新しい ID へ選択を付け直す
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
				ReleaseObject(it->second);
				_context.picking.Free(it->second.pickingId);
				_bindings.erase(it);
				std::erase(_selected, componentHandle.serial);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseObject(binding);
					_context.picking.Free(binding.pickingId);
				}
				_bindings.clear();
				_selected.clear();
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
				// 選択は描画物ごとの印(差分)。選択中だった描画物の印を 1 つずつ外す。
				for (const uint64_t componentHandle : _selected)
				{
					if (const auto it{ _bindings.find(componentHandle) }; it != _bindings.end() && it->second.object.IsValid())
					{
						PushSelected(it->second.object, false);
					}
				}
				_selected.clear();
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				const auto binding{ _bindings.find(componentHandle.serial) };
				if (binding == _bindings.end())
				{
					return;
				}
				const auto it{ std::find(_selected.begin(), _selected.end(), componentHandle.serial) };
				if (selected && it == _selected.end())
				{
					_selected.push_back(componentHandle.serial);
				}
				else if (!selected && it != _selected.end())
				{
					_selected.erase(it);
				}
				else
				{
					return; // 変わっていない
				}
				if (binding->second.object.IsValid())
				{
					PushSelected(binding->second.object, selected);
				}
			}

		private:
			struct State final
			{
				StaticMeshObjectId object{};              // 描画側の描画物(無効 = まだ無い / 外した)
				TResourcePtr<ResStaticMesh> boundMesh{};  // 描画物が使っている世代の資産(GPU 実体を生かすピン)
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid meshId{};
				std::vector<Guid> materialIds{}; // 上書き列+メッシュ既定列(影響判定用)
			};

			/** 描画物を外す変更を積み、ID と資産のピンを放す(ピッキング ID は残す = 同じ entity は同じ ID で出し直す)。 */
			void ReleaseObject(State& binding)
			{
				if (binding.object.IsValid())
				{
					_context.commands.Push<u8"StaticMesh.Remove">(&MeshFeature::RemoveStaticMesh, binding.object);
					_context.objectIds.staticMeshes.Release(binding.object);
					binding.object = StaticMeshObjectId{};
				}
				binding.boundMesh = TResourcePtr<ResStaticMesh>{}; // 外すコマンドを積んだ後に放す
			}

			[[nodiscard]] bool IsSelected(const uint64_t componentHandle) const noexcept
			{
				return std::find(_selected.begin(), _selected.end(), componentHandle) != _selected.end();
			}

			void PushTransform(const StaticMeshObjectId object, const Matrix44f& transform)
			{
				_context.commands.Push<u8"StaticMesh.SetTransform">(&MeshFeature::SetStaticMeshTransform, object, transform);
			}

			void PushSelected(const StaticMeshObjectId object, const bool selected)
			{
				_context.commands.Push<u8"StaticMesh.SetSelected">(&MeshFeature::SetStaticMeshSelected, object, selected);
			}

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
			std::unordered_map<uint64_t, State> _bindings{};
			std::vector<uint64_t> _selected{}; // 選択中の component(ComponentHandle.serial)
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateStaticMeshRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<StaticMeshRenderBinder>(context);
	}
}
