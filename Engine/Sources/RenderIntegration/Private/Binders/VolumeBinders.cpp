// 局所ボリューム系(FogVolume / ReflectionProbe / Decal)の binder。
#include "BinderCommon.h"
#include <ZnRenderIntegration/RenderResourceBridge.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/VolumetricFogFeature.h>
#include <ZnRenderer/ReflectionProbeFeature.h>
#include <ZnRenderer/DecalFeature.h>
#include <ZnRenderer/TextureRenderResource.h> // デカール直参照テクスチャの SRV 解決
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
				: _feature{ context.scene.GetVolumetricFogFeature() }
			{
			}

			~FogVolumeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return FogVolumeComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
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

				uint32_t& volume{ _bindings[componentHandle] };
				if (volume == 0)
				{
					volume = _feature.AcquireVolume(desc);
					if (volume == 0)
					{
						ZEN_LOG(LogRenderSceneBinder, Warning, u8"FogVolume の上限(16)を超えました。無視します");
					}
				}
				else
				{
					_feature.UpdateVolume(volume, desc);
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_feature.ReleaseVolume(it->second);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [componentHandle, volume] : _bindings)
				{
					_feature.ReleaseVolume(volume);
				}
				_bindings.clear();
			}

		private:
			VolumetricFogFeature& _feature;
			std::unordered_map<uint64_t, uint32_t> _bindings{}; // ComponentHandle → 局所ボリューム id(0 = 未取得)
		};

		class ReflectionProbeRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit ReflectionProbeRenderBinder(const RenderBindContext& context)
				: _feature{ context.scene.GetReflectionProbeFeature() }
			{
			}

			~ReflectionProbeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return ReflectionProbeComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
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
					binding.probe = _feature.AcquireProbe(desc); // 上限超過は無効ハンドル(以後 no-op)
					binding.capturePoint = capturePoint;
					return ComponentSyncResult::Tracked;
				}
				State& binding{ found->second };
				const Vector3f delta{ capturePoint - binding.capturePoint };
				const bool moved{ delta.LengthSquared() > 1e-6f };
				_feature.UpdateProbe(binding.probe, desc, /*requestCapture*/ moved);
				binding.capturePoint = capturePoint;
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_feature.ReleaseProbe(it->second.probe);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					_feature.ReleaseProbe(binding.probe);
				}
				_bindings.clear();
			}

		private:
			struct State final
			{
				ReflectionProbeHandle probe{};
				Vector3f capturePoint{}; // 直近のキャプチャ点(移動検出=再キャプチャ判定用)
			};

			ReflectionProbeFeature& _feature;
			std::unordered_map<uint64_t, State> _bindings{};
		};

		class DecalRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit DecalRenderBinder(const RenderBindContext& context)
				: _context{ context }
				, _feature{ context.scene.GetDecalFeature() }
			{
			}

			~DecalRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override
			{
				return DecalComponent::StaticTypeInfo();
			}

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state) override
			{
				DecalComponent& component{ *Cast<DecalComponent>(&base) };
				const uint64_t componentHandle{ component.GetComponentHandle().serial };
				State& binding{ _bindings[componentHandle] };
				binding.entityRaw = state.entityRaw;
				binding.textureIds.clear();
				bool unresolved{ false };

				// テクスチャ直参照 → bindless SRV。staleness 規則はメッシュと同じ(正本を引いて component へ
				// 書き戻し=reload 追従、未ロードは unresolved マーク=Ready 通知で再同期)。
				// 未解決チャンネルは InvalidBindlessIndex のまま=シェーダがそのチャンネルを書かない。
				const auto resolveTexture = [&](TResourcePtr<ResTexture> texture, auto&& writeBack) -> uint32_t
				{
					if (!texture.GetResourceId().IsValid())
					{
						return rhi::InvalidBindlessIndex; // 参照なし(チャンネル未使用)
					}
					binding.textureIds.push_back(texture.GetResourceId());
					TResourcePtr<ResTexture> fresh{ _context.resources.TryGet<ResTexture>(ResourceId{ texture.GetResourceId() }) };
					if (fresh && fresh.Get() != texture.Get())
					{
						texture = std::move(fresh);
						writeBack(texture);
					}
					else if (!fresh && !texture)
					{
						unresolved = true; // ロード要求はルート側の責務(Ready 通知の再同期で完成)
						return rhi::InvalidBindlessIndex;
					}
					const uint32_t srv{ texture ? _context.bridge.ResolveTexture(*texture) : rhi::InvalidBindlessIndex };
					if (srv == rhi::InvalidBindlessIndex)
					{
						unresolved = true; // CPU ピクセル未着/GPU 化失敗 → Ready 通知/再登録で再試行
					}
					return srv;
				};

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
				desc.albedoSrv = resolveTexture(component.GetAlbedo(),
					[&](const TResourcePtr<ResTexture>& texture) { component.SetAlbedo(texture); });
				desc.normalSrv = resolveTexture(component.GetNormal(),
					[&](const TResourcePtr<ResTexture>& texture) { component.SetNormal(texture); });
				desc.ormSrv = resolveTexture(component.GetOrm(),
					[&](const TResourcePtr<ResTexture>& texture) { component.SetOrm(texture); });

				binding.unresolved = unresolved;
				if (binding.decal == DecalHandle{})
				{
					binding.decal = _feature.AcquireDecal(desc);
				}
				else
				{
					_feature.UpdateDecal(binding.decal, desc);
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_feature.ReleaseDecal(it->second.decal);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [componentHandle, binding] : _bindings)
				{
					_feature.ReleaseDecal(binding.decal);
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
						// 初回解決待ちのデカール**のみ**(mesh 側は material の Ready が別途届く設計)。
						affected = change.typeId == ResTexture::kTypeId && binding.unresolved
							&& ContainsGuid(binding.textureIds, change.id);
						break;
					case RenderAssetChange::Kind::Reloaded:
						affected = change.typeId == ResTexture::kTypeId && ContainsGuid(binding.textureIds, change.id);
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
				DecalHandle decal{};
				bool unresolved{ false };
				uint64_t entityRaw{ 0 };
				std::vector<Guid> textureIds{}; // 直参照テクスチャ(albedo/normal/orm)
			};

			const RenderBindContext& _context;
			DecalFeature& _feature;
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
