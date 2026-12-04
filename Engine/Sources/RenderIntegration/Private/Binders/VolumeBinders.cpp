// 局所ボリューム系(FogVolume / ReflectionProbe / Decal)の binder。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): 同期点では「今の状態」と外す ID を
// コマンドで積むだけ。描画シーンへ書くのは各 Feature の Set / Remove のメソッド。持つのは描画物の ID。
#include "BinderCommon.h"
#include <ZnRenderer/DecalFeature.h>           // コマンドの宛先(メソッドのポインタを積むだけ。呼ばない)
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnEngine/Components/FogVolumeComponent.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Assets/ResTexture.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnRhi/RhiTypes.h> // rhi::InvalidBindlessIndex
#include <ZnCore/Reflection/Cast.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>
#include <utility>

namespace zen
{
	namespace
	{
		class FogVolumeRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit FogVolumeRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~FogVolumeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return FogVolumeComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const FogVolumeComponent& component{ *Cast<FogVolumeComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				// 箱 = entity の transform で [-1,1]³ を写した OBB。worldToLocal = 逆行列(スケール込み)なので局所半幅は 1、
				// 縁のフェード幅(m)は最大スケールで局所単位へ換算する。
				FogVolumeDesc desc{};
				desc.worldToLocal = state.transform.InverseFast();
				float maxScale{ 1e-3f };
				for (int axis{ 0 }; axis < 3; ++axis)
				{
					const Vector4f column{ state.transform.GetColumn(axis) };
					maxScale = (std::max)(maxScale, std::sqrt(column.GetX() * column.GetX() + column.GetY() * column.GetY() + column.GetZ() * column.GetZ()));
				}
				desc.halfExtent[0] = desc.halfExtent[1] = desc.halfExtent[2] = 1.0f;
				desc.density = component.Density();
				desc.albedo[0] = component.AlbedoR();
				desc.albedo[1] = component.AlbedoG();
				desc.albedo[2] = component.AlbedoB();
				desc.falloff = component.Falloff() / maxScale;

				FogVolumeObjectId& volume{ _bindings[componentHandle] };
				if (!volume.IsValid())
				{
					volume = _context.objectIds.fogVolumes.Allocate();
				}
				// 上限(16)を超えた分は適用側が警告して描かない(コマンドが来るたびに取り直しを試す)。
				_context.commands.Push<u8"FogVolume.Set">(&VolumetricFogFeature::SetFogVolume, volume, desc);
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseRenderObject<u8"FogVolume.Remove">(_context, it->second, &VolumetricFogFeature::RemoveFogVolume, _context.objectIds.fogVolumes);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, volume] : _bindings)
				{
					ReleaseRenderObject<u8"FogVolume.Remove">(_context, volume, &VolumetricFogFeature::RemoveFogVolume, _context.objectIds.fogVolumes);
				}
				_bindings.clear();
			}

		private:
			const RenderBindContext& _context;
			std::unordered_map<uint64_t, FogVolumeObjectId> _bindings{}; // ComponentHandle → 描画物の ID
		};

		class ReflectionProbeRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit ReflectionProbeRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~ReflectionProbeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return ReflectionProbeComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const ReflectionProbeComponent& component{ *Cast<ReflectionProbeComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };

				// component + transform → feature の純データ記述(shape は生値。Renderer は Engine の enum を知らない)。
				ReflectionProbeDesc desc{};
				desc.position = state.translation;
				desc.rotation = state.rotation;
				desc.shape = static_cast<uint8_t>(component.GetShape());
				desc.influenceRadius = component.GetInfluenceRadius();
				desc.boxHalfExtents = component.GetBoxExtents();
				desc.transitionDistance = component.GetTransitionDistance();
				desc.brightness = component.GetBrightness();
				desc.captureOffset = component.GetCaptureOffset();
				// 再キャプチャ判定は**キャプチャ点**(位置 + 回転で写した captureOffset)で行う(焼きは高コスト。
				// 形状/範囲/回転の変更は映り込みの中身を変えないので Update(影響ブレンド)だけでよい)。
				const Vector3f capturePoint{ state.translation + state.rotation.RotateVector(desc.captureOffset) };

				const auto found{ _bindings.find(componentHandle) };
				if (found == _bindings.end())
				{
					State& binding{ _bindings[componentHandle] };
					binding.probe = _context.objectIds.reflectionProbes.Allocate(); // 上限超過は適用側で無効ハンドルになる(以後 no-op)
					binding.capturePoint = capturePoint;
					_context.commands.Push<u8"ReflectionProbe.Set">(&ReflectionProbeFeature::SetProbe, binding.probe, desc, false);
					return ComponentSyncResult::Tracked;
				}
				State& binding{ found->second };
				const Vector3f delta{ capturePoint - binding.capturePoint };
				const bool moved{ delta.LengthSquared() > 1e-6f };
				_context.commands.Push<u8"ReflectionProbe.Set">(&ReflectionProbeFeature::SetProbe, binding.probe, desc, /*requestCapture*/ moved);
				binding.capturePoint = capturePoint;
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseRenderObject<u8"ReflectionProbe.Remove">(_context, it->second.probe, &ReflectionProbeFeature::RemoveProbe,
						_context.objectIds.reflectionProbes);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseRenderObject<u8"ReflectionProbe.Remove">(_context, binding.probe, &ReflectionProbeFeature::RemoveProbe,
						_context.objectIds.reflectionProbes);
				}
				_bindings.clear();
			}

		private:
			struct State final
			{
				ReflectionProbeObjectId probe{};
				Vector3f capturePoint{}; // 直近のキャプチャ点(移動検出=再キャプチャ判定用)
			};

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, State> _bindings{};
		};

		class DecalRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit DecalRenderBinder(const RenderBindContext& context)
				: _context{ context }
			{
			}

			~DecalRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return DecalComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				DecalComponent& component{ *Cast<DecalComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.materialId = component.GetMaterial().GetResourceId();
				binding.unresolved = false;

				DecalDesc desc{};
				desc.position = state.translation;
				desc.rotation = state.rotation;
				desc.halfExtents = component.GetExtents();
				desc.opacity = component.GetOpacity();
				desc.edgeFade = component.GetEdgeFade();
				desc.angleFadeStartDeg = component.GetAngleFadeStart();
				desc.angleFadeEndDeg = component.GetAngleFadeEnd();
				const LinearColor& tint{ component.GetTint() };
				desc.tint[0] = tint.GetR();
				desc.tint[1] = tint.GetG();
				desc.tint[2] = tint.GetB();
				desc.tint[3] = tint.GetA();
				desc.sortOrder = component.GetSortOrder();
				desc.instanceSeed = MeshFeature::InstanceRandomSeedFrom(state.entityRaw); // メッシュと同じ規則

				// ---- デカールのマテリアル(Blend Mode = Decal。Docs/Design/Decal.md)。未設定・未 Ready・Decal 以外 = 描かない
				//      (PSO 無効のまま = 描画側が並べない)。staleness 規則はメッシュ・海と同じ(正本を引き、差し替わったら書き戻す。
				//      未ロードは Ready 通知で再同期。ロードの要求はルート側の責務)。
				if (binding.materialId.IsValid())
				{
					const ResourceId materialId{ binding.materialId };
					TResourcePtr<ResMaterial> fresh{ _context.resources.TryGet<ResMaterial>(materialId) };
					if (!fresh)
					{
						binding.unresolved = true;
					}
					else
					{
						if (fresh.Get() != component.GetMaterial().Get())
						{
							component.SetMaterial(fresh);
						}
						if (fresh->IsDecal())
						{
							const MeshMaterialBinding materialBinding{ _context.bridge.ResolveMaterial(*fresh) };
							desc.outsidePipeline = materialBinding.decalOutsidePipeline;
							desc.insidePipeline = materialBinding.decalInsidePipeline;
							desc.paramOffset = materialBinding.paramOffset;
							// テクスチャストリーミングの要求先(メッシュと同じ一覧。箱の画面上の大きさから要求する)。
							static_assert(DecalDesc::kMaxStreamingTextures == MeshMaterialBinding::kMaxStreamingTextures);
							desc.streamingTextureCount = materialBinding.streamingTextureCount;
							for (uint32_t index{ 0 }; index < materialBinding.streamingTextureCount; ++index)
							{
								desc.streamingTextureSrvs[index] = materialBinding.streamingTextureSrvs[index];
								desc.streamingTextureInvUvScales[index] = materialBinding.streamingTextureInvUvScales[index];
							}
						}
						else if (_nonDecalWarned != materialId)
						{
							_nonDecalWarned = materialId; // 毎同期のスパムを避けて 1 回だけ
							ZEN_LOG(LogRenderSceneBinder, Warning,
								u8"Decal のマテリアルが Blend Mode = Decal ではありません(このデカールは描きません): guid={Guid}",
								fresh.GetResourceId().ToString().GetData());
						}
					}
				}

				if (!binding.decal.IsValid())
				{
					binding.decal = _context.objectIds.decals.Allocate();
				}
				_context.commands.Push<u8"Decal.Set">(&DecalFeature::SetDecal, binding.decal, desc);
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseRenderObject<u8"Decal.Remove">(_context, it->second.decal, &DecalFeature::RemoveDecal, _context.objectIds.decals);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (auto& [componentHandle, binding] : _bindings)
				{
					ReleaseRenderObject<u8"Decal.Remove">(_context, binding.decal, &DecalFeature::RemoveDecal, _context.objectIds.decals);
				}
				_bindings.clear();
			}

			void CollectAffectedEntities(const RenderAssetChange& change, std::vector<uint64_t>& out) override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					bool affected{ false };
					switch (change.kind)
					{
					case RenderAssetChange::Kind::Ready:
						// 初回解決待ちのデカール**のみ**。
						affected = change.typeId == ResMaterial::kTypeId && binding.unresolved && binding.materialId == change.id;
						break;
					case RenderAssetChange::Kind::Reloaded:
						// マテリアルの差し替え・結線の破棄(テクスチャの到着で引き直す等)= パラメータの位置・PSO が変わりうる。
						affected = change.typeId == ResMaterial::kTypeId && binding.materialId == change.id;
						break;
					case RenderAssetChange::Kind::PathRegistered:
						affected = binding.unresolved;
						break;
					}
					if (affected)
					{
						out.push_back(binding.entityRaw);
					}
				}
			}

		private:
			struct State final
			{
				DecalObjectId decal{};
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				Guid materialId{};
			};

			const RenderBindContext& _context;
			ResourceId _nonDecalWarned{}; // Decal でないマテリアルの警告を出した material id(1 回だけ)
			std::unordered_map<uint64_t, State> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreateFogVolumeRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<FogVolumeRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateReflectionProbeRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<ReflectionProbeRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreateDecalRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<DecalRenderBinder>(context);
	}
}
