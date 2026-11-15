#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/MeshFeature.h>
#include <ZnRenderer/SkinningFeature.h>
#include <ZnRenderer/SkinFrameUpdate.h>
#include <ZnRenderer/SkinnedMeshRenderResource.h>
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
		* SkinnedMeshComponent → MeshFeature(base ジオメトリ)+ SkinningFeature(スキン済み VB×2+palette)。
		* 毎フレーム(BeginFrame)でポーズ palette・swept 境界・離散 LOD を確定し、スキン済み SRV を MeshFeature へ差し込む。
		*/
		class SkinnedMeshRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit SkinnedMeshRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _meshFeature{ context.scene.GetMeshFeature() }
				, _skinningFeature{ context.scene.GetSkinningFeature() }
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

				const SkinnedMeshRenderResource* resource{ mesh ? _context.bridge.ResolveSkinnedMesh(*mesh) : nullptr };
				if (resource == nullptr)
				{
					// 未解決(参照はあるがロード/GPU 化未完)。取得済みの handle は外して再試行を待つ。
					_meshFeature.ReleaseMesh(binding.mesh);
					_skinningFeature.Release(binding.skinning);
					binding.mesh = MeshHandle{};
					binding.skinning = SkinningHandle{};
					binding.unresolved = true;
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
				// LOD 切替(BeginFrame)の SetMesh 用に slot 結線を保持し、Sync 直後は LOD0 に戻す
				// (選択は次の BeginFrame が視点からやり直す)。
				binding.slotMaterials = materials.slots;
				binding.lod = 0;

				if (binding.mesh == MeshHandle{})
				{
					// MeshFeature には base(頂点/メッシュレット)を登録し、スキン済み SRV は毎フレーム
					// BeginFrame が差し込む(vertexBufferSrv 差し替えの一点接続)。
					binding.mesh = _meshFeature.AcquireMesh(resource->Base(), std::move(materials.slots), state.transform);
					binding.skinning = _skinningFeature.Acquire(resource);
					binding.paletteDriven = false;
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
					_meshFeature.SetMesh(binding.mesh, resource->Base(), std::move(materials.slots));
					_meshFeature.SetTransform(binding.mesh, state.transform);
					// メッシュ差し替え(hot-reload の新世代)は SkinningFeature の source ごと作り直す —
					// weight/inverseBind/頂点容量は source 所有で、SetLod だけでは旧メッシュのスキン定義で
					// 新ジオメトリを変形してしまう。Acquire は palette=identity で初期化される。
					const SkinnedInstance* instance{ _skinningFeature.GetInstance(binding.skinning) };
					if (instance == nullptr || instance->source != resource)
					{
						_skinningFeature.Release(binding.skinning);
						binding.skinning = _skinningFeature.Acquire(resource);
						binding.paletteDriven = false;
					}
					else
					{
						_skinningFeature.SetLod(binding.skinning, 0); // 表示(LOD0)とスキニングの整合
					}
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
				ReleaseHandles(it->second);
				_bindings.erase(it);
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseHandles(binding);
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

			/**
			* 今フレームの入力を求める(フレームに 1 回・描画より前・アニメ評価より後)。**描画シーンへは書かない**:
			* 求めた値を frame.skinFrame(SkinFrameUpdate)へ積み、書くのは適用側(ApplySkinFrame)。各 binding について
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
					if (binding.skinning == SkinningHandle{} || binding.mesh == MeshHandle{})
					{
						continue;
					}
					const SkinnedInstance* instance{ _skinningFeature.GetInstance(binding.skinning) };
					if (instance == nullptr || instance->source == nullptr)
					{
						continue;
					}
					const SkinnedMeshRenderResource& source{ *instance->source };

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
					entry.skinning = binding.skinning;
					entry.mesh = binding.mesh;
					if (desiredLod != binding.lod)
					{
						binding.lod = desiredLod;
						// 表示ジオメトリ(頂点/インデックス/メッシュレット/submesh)とスキニングを同時に切替(適用側)。
						entry.lodChanged = true;
						entry.materialOffset = static_cast<uint32_t>(out.materials.size());
						entry.materialCount = static_cast<uint32_t>(binding.slotMaterials.size());
						out.materials.insert(out.materials.end(), binding.slotMaterials.begin(), binding.slotMaterials.end());
					}
					entry.lod = binding.lod;
					const uint32_t activeLod{ binding.lod };

					// palette: アニメ評価済みならポーズから(生 float API)。joint 集合は**現 LOD の palette**。
					// 供給が**止まった**とき(コンポーネント除去/プレビューのコントローラ切替)は identity へ
					// 明示的に戻す — SetPalette は永続なので、戻さないと最後のアニメポーズで固まったままになる。
					const Span<const uint64_t> paletteHashes{ source.LodSkinJointPathHashes(activeLod) };
					palette.resize(paletteHashes.size());
					static_assert(sizeof(SkinningPaletteRecord) == 12 * sizeof(float));
					const bool driven{ animation != nullptr && animation->BuildPalette(binding.entityRaw,
						paletteHashes, source.LodInverseBind(activeLod), reinterpret_cast<float*>(palette.data())) };
					const auto pushPalette = [&]()
					{
						entry.setPalette = true;
						entry.paletteOffset = static_cast<uint32_t>(out.palettes.size());
						entry.paletteCount = static_cast<uint32_t>(palette.size());
						out.palettes.insert(out.palettes.end(), palette.begin(), palette.end());
					};
					if (driven)
					{
						pushPalette();
						binding.paletteDriven = true;
					}
					else if (binding.paletteDriven)
					{
						for (SkinningPaletteRecord& record : palette)
						{
							for (int i = 0; i < 12; ++i) { record.rows[i] = 0.0f; }
							record.rows[0] = record.rows[5] = record.rows[10] = 1.0f;
						}
						pushPalette();
						binding.paletteDriven = false;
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
				MeshHandle mesh{};
				SkinningHandle skinning{};
				uint32_t pickingId{ 0 };
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid meshId{};
				std::vector<Guid> materialIds{};
				uint32_t lod{ 0 };                               // 離散 LOD(選択は BeginFrame)
				bool paletteDriven{ false };                     // 前フレームにポーズ供給で SetPalette したか
				std::vector<MeshMaterialBinding> slotMaterials{}; // LOD 切替時の SetMesh 用(全 LOD 共有)
			};

			void ReleaseHandles(State& binding)
			{
				_meshFeature.ReleaseMesh(binding.mesh);
				_skinningFeature.Release(binding.skinning);
				_context.picking.Free(binding.pickingId);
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
			MeshFeature& _meshFeature;
			SkinningFeature& _skinningFeature;
			std::unordered_map<uint64_t, State> _bindings{};
			std::vector<SkinningPaletteRecord> _paletteScratch{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateSkinnedMeshRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<SkinnedMeshRenderBinder>(context);
	}
}
