#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/MeshFeature.h> // InstanceRandomSeedFrom
#include <ZnRenderer/RenderAssetKey.h>
#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
#include <ZnRenderer/SkinningFeature.h> // コマンドの宛先(メソッドのポインタを積むだけ。呼ばない)
#include <ZnEngine/Components/SkinnedMeshComponent.h>
#include <ZnEngine/Animation/SkinnedPoseSource.h>
#include <ZnEngine/Assets/ResMaterial.h>
#include <ZnEngine/Assets/ResSkinnedMesh.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnMeshCook/SkinnedMesh.h> // SkinnedRenderMeshData(境界の読み)
#include <ZnCore/Console/Console.h> // r.SkinnedMesh.ForceLod
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		// 離散 LOD の強制(-1 = 画面被覆率で自動。0.. = 固定。SkinnedMeshLod.md)。
		static CVarInt GCVarSkinnedForceLod(u8"r.SkinnedMesh.ForceLod", -1,
			u8"スキンメッシュ離散LOD強制: -1=自動(画面被覆率) 0..=固定");

		/**
		* SkinnedMeshComponent → 描画シーンのスキンメッシュ(コマンド。§7-7)。**feature を呼ばない・描画シーンを読まない**:
		*  - 同期点(Sync): 「今の状態」(資産のキー・材質の結線・姿勢)と外す ID を、コマンドで積む。
		*    適用側(SkinningFeature::SetSkinnedMesh)が MeshFeature(base ジオメトリ)+ SkinningFeature(スキン済み VB×2 + palette)を作る。
		*  - 毎フレーム(BeginFrame): ポーズ palette・swept 境界・離散 LOD を求めて、同じ ID 宛ての入力(SkinFrameUpdate)に積む。
		* 持つのは RenderObjectId・送った世代の資産のピン・GPU 実体への読み取り用の参照(境界・LOD・joint の表を読む)。
		* GPU 実体は、準備済みの物だけを使う(bridge.FindOrRequestSkinnedMesh。作るのは描画フレームの頭)。寿命は静的メッシュと同じ規則:
		* 送った世代の資産のピン(boundMesh)が GPU 実体を生かし、再読み込みの間は古い世代で描き続ける。
		*/
		class SkinnedMeshRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit SkinnedMeshRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~SkinnedMeshRenderBinder() override
			{
				ReleaseAll();
			}

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return SkinnedMeshComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				SkinnedMeshComponent& component{ *Cast<SkinnedMeshComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// StaticMesh と同じ staleness 規則(常に正本を引く/keep-old/未ロードは Ready 通知で再同期)。
				TResourcePtr<ResSkinnedMesh> mesh{ component.Mesh() };
				bool unresolved{ false };
				if (mesh.GetResourceId().IsValid())
				{
					TResourcePtr<ResSkinnedMesh> fresh{
						_context.resources.TryGet<ResSkinnedMesh>(ResourceId{ mesh.GetResourceId() }, LoadPolicy::SelfOnly) };
					if (fresh && fresh.Get() != mesh.Get())
					{
						const bool firstResolve{ !mesh.IsValid() };
						mesh = std::move(fresh);
						component.SetMesh(mesh);
						// エンティティごとに 1 行なので Debug(F-018。StaticMesh と同じ)。
						ZEN_LOG(LogRenderSceneBinder, Debug, u8"SkinnedMesh を{Action}しました: guid={Guid}",
							firstResolve ? u8"解決" : u8"差し替え(reload)", mesh.GetResourceId().ToString().GetData());
					}
					else if (!fresh)
					{
						unresolved = true;
					}
				}

				if (!mesh && !mesh.GetResourceId().IsValid())
				{
					Release(component.GetComponentHandle());
					return ComponentSyncResult::NotTracked;
				}

				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.meshId = mesh.GetResourceId();

				// 準備済みの GPU 実体があるか。まだなら準備を要求して未解決のまま待つ(準備が終わると Ready の通知で結び直される。§7-6)。
				const SkinnedMeshRenderResource* resource{ mesh ? _context.bridge.FindOrRequestSkinnedMesh(*mesh) : nullptr };
				if (resource == nullptr)
				{
					binding.unresolved = true;
					if (!(binding.object.IsValid() && binding.boundMesh.GetResourceId() == binding.meshId))
					{
						// 別の資産へ指し替えた / 最初から未解決(ロード待ち・準備待ち・失敗): 描画物を外して待つ。
						ReleaseObject(binding);
					}
					// それ以外 = 同じ資産の、まだ使えない世代を待っている(再読み込み): 今の表示を保つ(描いているのは boundMesh の世代で、
					// ピンが GPU 実体を生かしている。binding.resource もその世代のまま = 毎フレームの入力は今までどおり作れる)。
					return ComponentSyncResult::Tracked;
				}

				// slot 数は**全 LOD の submesh**を跨いだ最大(LOD 切替でも同じ結線を使い回す)。
				uint32_t slotCount{ 1 };
				for (uint32_t lod = 0; lod < resource->LodCount(); ++lod)
				{
					for (const SubMesh& subMesh : resource->LodBase(lod).SubMeshes())
					{
						slotCount = (subMesh.materialSlot + 1 > slotCount) ? (subMesh.materialSlot + 1) : slotCount;
					}
				}
				SlotMaterialResolution materials{
					ResolveSlotMaterials(_context, slotCount, component.OverrideMaterials(), mesh->DefaultMaterials()) };
				binding.unresolved = unresolved || materials.unresolved;
				binding.materialIds = std::move(materials.materialIds);
				if (materials.pipelinesPending)
				{
					// マテリアルの PSO を待っている: 既定のマテリアルで一瞬出さない。まだ無い描画物は作らず、ある描画物は今の状態を保つ。
					// 揃うと Ready の通知で結び直される(スキンメッシュの姿勢は、その時の状態で届く)。
					return ComponentSyncResult::Tracked;
				}
				// 適用の直後の表示とスキニングは LOD0。LOD の選択は毎フレーム BeginFrame が視点から求めて「今フレームの LOD」として
				// 渡し、切り替えは適用側が今の状態と比べて行う。

				const bool created{ !binding.object.IsValid() };
				if (created)
				{
					binding.object = _context.objectIds.skinnedMeshes.Allocate();
					if (binding.pickingId == 0)
					{
						binding.pickingId = _context.picking.Allocate(state.entityRaw);
					}
				}
				// 今の状態を丸ごと積む(適用側は「無ければ作り、あれば置き換える」。資産の差し替えではスキニングの source も作り直す)。
				// Per-Instance Random の種 = entity から(同じ entity は作り直しても同じ値。永続化はレベルの読み順に依存 = MaterialObjectContext.md §3.2)。
				_context.commands.Push<u8"SkinnedMesh.Set">(&SkinningFeature::SetSkinnedMesh, binding.object,
					RenderAssetKey{ mesh->SourceGuid(), mesh->Generation() }, std::move(materials.slots), state.transform,
					binding.pickingId, MeshFeature::InstanceRandomSeedFrom(state.entityRaw));
				binding.resource = resource;
				binding.boundMesh = mesh; // 送った世代を生かす
				if (created && IsSelected(componentHandle))
				{
					EmitSelection(); // 選択中の component の描画物を作り直した: 新しい ID で選択を送り直す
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
				_selected.clear();
				EmitSelection();
			}

			void SetSelected(const ComponentHandle componentHandle, const bool selected) override
			{
				if (!_bindings.contains(componentHandle.serial))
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
				EmitSelection();
			}

			/**
			* 今フレームの入力を求める(フレームに 1 回・描画より前・アニメ評価より後)。**描画シーンへは書かない・読まない**:
			* 求めた値を frame.skinFrame(SkinFrameUpdate)へ積み、書くのは適用側(ApplySkinFrame)。
			* 積むのは**今フレームの値そのもの**(前のフレームとの差ではない)。「前に何を渡したか」をここでは覚えない。
			* 各 binding について
			*  - animation(null 可)からポーズ palette を引く(無ければ identity=変形なし)
			*  - swept 境界(前∪現ポーズ)or cook の量子化 AABB(フォールバック)
			*  - 離散 LOD の選択(画面被覆率 = 境界球半径 / (距離 × tan(fovY/2))。SkinnedMeshLod.md)
			*/
			void BeginFrame(const RenderFrameContext& frame) override
			{
				SkinFrameUpdate& out{ *frame.skinFrame };
				out.valid = true; // スキンメッシュが無くても、バッファの入れ替え(SkinningFeature::BeginFrame)は毎フレーム要る
				out.frameIndex = frame.frameIndex;
				const ISkinnedPoseSource* animation{ frame.animation };
				const SkinnedLodView& lodView{ frame.lodView };
				std::vector<SkinningPaletteRecord>& palette{ _paletteScratch };
				for (auto& [componentHandle, binding] : _bindings)
				{
					if (!binding.object.IsValid() || binding.resource == nullptr)
					{
						continue; // 描画物が無い(未解決)
					}
					const SkinnedMeshRenderResource& source{ *binding.resource };

					// 境界: swept(前∪現ポーズ)を優先。ポーズ未評価は cook の量子化 AABB(常に保守的)。
					// LOD 選択にも使うため palette より先に確定する。joint 集合は LOD0(全 LOD で安定)。
					Vector3f cookCenter{};
					float cookRadius{ 0.0f };
					{
						const Vector3f boundsMin{ source.QuantBoundsMin() };
						const Vector3f boundsMax{ source.QuantBoundsMax() };
						cookCenter = (boundsMin + boundsMax) * 0.5f;
						cookRadius = ((boundsMax - boundsMin) * 0.5f).Length();
					}
					Vector3f center{ cookCenter };
					float radius{ cookRadius };
					const bool haveSwept{ animation != nullptr && animation->BuildSweptBounds(
						binding.entityRaw, source.SkinJointPathHashes(), source.JointBounds(), center, radius) };
					if (!haveSwept)
					{
						center = cookCenter;
						radius = cookRadius;
					}

					// 離散 LOD の選択: しきい値は降順(0.5, 0.25, ...)なので、被覆率を下回った最後の段を採る。
					const uint32_t lodCount{ source.LodCount() };
					uint32_t desiredLod{ 0 };
					if (lodCount > 1)
					{
						if (const int32_t force{ GCVarSkinnedForceLod.Get() }; force >= 0)
						{
							desiredLod = (std::min)(static_cast<uint32_t>(force), lodCount - 1);
						}
						else if (lodView.forceLod >= 0)
						{
							// 視点別の強制(プレビュー窓の preview.lod 等)。グローバルデバッグ CVar の次点。
							desiredLod = (std::min)(static_cast<uint32_t>(lodView.forceLod), lodCount - 1);
						}
						else if (lodView.valid)
						{
							const Vector3f toCenter{ center - lodView.position };
							const float distance{ (std::max)(toCenter.Length(), 1.0e-3f) };
							const float coverage{ radius / (distance * (std::max)(lodView.tanHalfFovY, 1.0e-3f)) };
							for (uint32_t lod = 1; lod < lodCount; ++lod)
							{
								if (coverage < source.LodScreenSize(lod))
								{
									desiredLod = lod;
								}
							}
						}
					}
					SkinFrameEntry entry{};
					entry.object = binding.object;
					// 今フレームの LOD。表示ジオメトリとスキニングの切り替えは、適用側が今の LOD と比べて行う。
					entry.lod = desiredLod;
					const uint32_t activeLod{ desiredLod };

					// palette: アニメ評価済みならポーズから(生 float API)。joint 集合は**今フレームの LOD の palette**。
					// 供給が無いフレームは posed = false(変形なし)と伝える。前のポーズを消すのは適用側の仕事。
					const Span<const uint64_t> paletteHashes{ source.LodSkinJointPathHashes(activeLod) };
					palette.resize(paletteHashes.size());
					static_assert(sizeof(SkinningPaletteRecord) == 12 * sizeof(float));
					const bool driven{ animation != nullptr && animation->BuildPalette(binding.entityRaw,
						paletteHashes, source.LodInverseBind(activeLod), reinterpret_cast<float*>(palette.data())) };
					if (driven)
					{
						entry.posed = true;
						entry.paletteOffset = static_cast<uint32_t>(out.palettes.size());
						entry.paletteCount = static_cast<uint32_t>(palette.size());
						out.palettes.insert(out.palettes.end(), palette.begin(), palette.end());
					}

					// dst 量子化窓をポーズ境界へ追従(cook AABB は自 FBX のクリップしか sweep していない)。
					// ただし **palette が駆動されているときだけ**: BuildSweptBounds が境界を返しても BuildPalette が
					// 拒否 = identity(bind pose 頂点)なら、ポーズ窓は bind 位置を包まないので cook AABB へ戻す。
					const bool poseWindow{ haveSwept && driven };
					entry.windowCenter = poseWindow ? center : cookCenter;
					entry.windowRadius = poseWindow ? radius : cookRadius;
					entry.boundsCenter = center;
					entry.boundsRadius = radius;
					out.entries.push_back(entry);
				}
			}

		private:
			struct State final
			{
				SkinnedMeshObjectId object{};                         // 描画側の描画物(無効 = まだ無い / 外した)
				// 描画物が使っている GPU 実体(読み取り専用: 境界・LOD・joint の表)。object が有効な間だけ非 null。
				// 寿命: boundMesh のピンが、その世代の資産と GPU 実体を生かす(GPU 実体は、資産が消えた後に退役する)。
				const SkinnedMeshRenderResource* resource{ nullptr };
				TResourcePtr<ResSkinnedMesh> boundMesh{};             // 描画物が使っている世代の資産
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid meshId{};
				std::vector<Guid> materialIds{};
			};

			/** 描画物を外すコマンドを積み、ID と資産のピンを放す(ピッキング ID は残す = 同じ entity は同じ ID で出し直す)。 */
			void ReleaseObject(State& binding)
			{
				if (binding.object.IsValid())
				{
					_context.commands.Push<u8"SkinnedMesh.Remove">(&SkinningFeature::RemoveSkinnedMesh, binding.object);
					_context.objectIds.skinnedMeshes.Release(binding.object);
					binding.object = SkinnedMeshObjectId{};
				}
				binding.resource = nullptr;
				binding.boundMesh = TResourcePtr<ResSkinnedMesh>{};
			}

			[[nodiscard]] bool IsSelected(const uint64_t componentHandle) const noexcept
			{
				return std::find(_selected.begin(), _selected.end(), componentHandle) != _selected.end();
			}

			/** 選択中のスキンメッシュの一覧を、今の値そのものとして積む(差分ではない。適用側が前の一覧と入れ替える)。 */
			void EmitSelection()
			{
				std::vector<SkinnedMeshObjectId> selection{};
				selection.reserve(_selected.size());
				for (const uint64_t componentHandle : _selected)
				{
					if (const auto it{ _bindings.find(componentHandle) }; it != _bindings.end() && it->second.object.IsValid())
					{
						selection.push_back(it->second.object);
					}
				}
				_context.commands.Push<u8"SkinnedMesh.SetSelection">(&SkinningFeature::SetSkinnedMeshSelection, std::move(selection));
			}

			[[nodiscard]] static bool IsAffected(const State& binding, const RenderAssetChange& change) noexcept
			{
				switch (change.kind)
				{
				case RenderAssetChange::Kind::Ready:
					if (change.typeId == ResSkinnedMesh::kTypeId)
					{
						return binding.meshId == change.id;
					}
					if (change.typeId == ResMaterial::kTypeId)
					{
						return binding.unresolved && ContainsGuid(binding.materialIds, change.id);
					}
					return false;
				case RenderAssetChange::Kind::Reloaded:
					if (change.typeId == ResSkinnedMesh::kTypeId)
					{
						return binding.meshId == change.id;
					}
					if (change.typeId == ResMaterial::kTypeId)
					{
						return ContainsGuid(binding.materialIds, change.id);
					}
					return false;
				case RenderAssetChange::Kind::PathRegistered:
					return binding.unresolved;
				}
				return false;
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, State> _bindings{};
			std::vector<uint64_t> _selected{}; // 選択中の component(ComponentHandle.serial)
			std::vector<SkinningPaletteRecord> _paletteScratch{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateSkinnedMeshRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<SkinnedMeshRenderBinder>(context);
	}
}
