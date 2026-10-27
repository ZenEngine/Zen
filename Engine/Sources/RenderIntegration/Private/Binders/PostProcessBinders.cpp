// ポストプロセス(Volume / カメラ / Effect)の binder(Docs/Design/PostProcessRegistry.md §6)。
// 3 系統とも同じ Entity 単位のレコード(RenderScene の PostProcessVolumeFeature)へ書く。紐づけは「同じ Entity」だけ:
//   PostProcessVolume と同居 → その Volume のレイヤ / CameraComponent と同居 → そのカメラのレイヤ。
// Effect 自身は「どちら用か」を持たない。core が Entity 単位で再同期するので、3 つの binder の呼ばれる順に依存しない(全て upsert)。
#include "BinderCommon.h"
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h>
#include <ZnEngine/Components/PostProcessVolume.h>
#include <ZnEngine/Components/CameraComponent.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnCore/Math/Vector4.h>
#include <algorithm>
#include <cmath>
#include <unordered_map>

namespace zen
{
	namespace
	{
		/** Transform(world 行列)から Volume の記述を作る: 回転・平行移動は worldToLocal へ、スケールは寸法へ畳む。 */
		[[nodiscard]] PostProcessVolumeDesc MakeVolumeDesc(const PostProcessVolume& volume, const EntityRenderState& state)
		{
			PostProcessVolumeDesc desc{};
			desc.global = volume.IsGlobal();
			desc.shape = volume.GetShape() == VolumeShapeKind::Sphere ? PostProcessVolumeShape::Sphere : PostProcessVolumeShape::Box;
			desc.blendDistance = (std::max)(volume.GetBlendDistance(), 0.0f);
			desc.weight = volume.GetWeight();
			desc.priority = volume.GetPriority();

			// 各軸のスケール = world 行列の列ベクトルの長さ。局所空間は回転 + 平行移動だけ(core が解いた rotation / translation から作る。
			// 寸法は world 単位のまま)なので、スケールは寸法へ畳む。
			float scale[3]{};
			for (int32_t axis{ 0 }; axis < 3; ++axis)
			{
				const Vector4f column{ state.transform.GetColumn(axis) };
				scale[axis] = (std::max)(std::sqrt(column.GetX() * column.GetX() + column.GetY() * column.GetY() + column.GetZ() * column.GetZ()), 1e-6f);
			}
			desc.worldToLocal = Matrix44f::FromScaleRotationTranslation(Vector3f{ 1.0f, 1.0f, 1.0f }, state.rotation, state.translation).InverseFast();
			if (desc.shape == PostProcessVolumeShape::Sphere)
			{
				// Sphere は uniform scale 前提(非一様はエディタ側で検出する契約)。最大軸で半径を取る。
				const float radius{ volume.GetRadius() * (std::max)({ scale[0], scale[1], scale[2] }) };
				desc.halfExtents = Vector3f{ radius, radius, radius };
			}
			else
			{
				const Vector3f half{ volume.GetHalfExtents() };
				desc.halfExtents = Vector3f{ half.GetX() * scale[0], half.GetY() * scale[1], half.GetZ() * scale[2] };
			}
			return desc;
		}

		class PostProcessVolumeRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PostProcessVolumeRenderBinder(const RenderBindContext& context) : _feature{ context.scene.GetPostProcessVolumeFeature() } {}
			~PostProcessVolumeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return PostProcessVolume::StaticTypeInfo(); }

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const PostProcessVolume& volume{ *Cast<PostProcessVolume>(&base) };
				_entities[volume.GetComponentHandle().serial] = state.entityRaw;
				_feature.UpsertVolume(state.entityRaw, MakeVolumeDesc(volume, state));
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _entities.find(componentHandle.serial) }; it != _entities.end())
				{
					_feature.RemoveVolume(it->second);
					_entities.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, entityRaw] : _entities) { _feature.RemoveVolume(entityRaw); }
				_entities.clear();
			}

		private:
			PostProcessVolumeFeature& _feature;
			std::unordered_map<uint64_t, uint64_t> _entities{}; // ComponentHandle → entityRaw
		};

		class PostProcessCameraRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PostProcessCameraRenderBinder(const RenderBindContext& context) : _feature{ context.scene.GetPostProcessVolumeFeature() } {}
			~PostProcessCameraRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return CameraComponent::StaticTypeInfo(); }

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const CameraComponent& camera{ *Cast<CameraComponent>(&base) };
				_entities[camera.GetComponentHandle().serial] = state.entityRaw;
				_feature.UpsertCamera(state.entityRaw, camera.GetPostProcessWeight());
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _entities.find(componentHandle.serial) }; it != _entities.end())
				{
					_feature.RemoveCamera(it->second);
					_entities.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, entityRaw] : _entities) { _feature.RemoveCamera(entityRaw); }
				_entities.clear();
			}

		private:
			PostProcessVolumeFeature& _feature;
			std::unordered_map<uint64_t, uint64_t> _entities{};
		};

		/** 全 Effect(基底で受ける = BloomEffect 等の派生と、プラグインの Effect も同じ binder)。 */
		class PostProcessEffectRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PostProcessEffectRenderBinder(const RenderBindContext& context) : _feature{ context.scene.GetPostProcessVolumeFeature() } {}
			~PostProcessEffectRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return PostProcessEffectComponent::StaticTypeInfo(); }

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const PostProcessEffectComponent& effect{ *Cast<PostProcessEffectComponent>(&base) };
				const int32_t slot{ effect.ParamsSlot() };
				if (slot < 0)
				{
					ZEN_LOG(LogRenderSceneBinder, Warning, u8"PostProcess Effect '{Name}' の Params 型が登録されていません(PostProcessRegistry::Register)。無視します",
						effect.GetTypeInfo().GetName());
					return ComponentSyncResult::NotTracked;
				}
				Binding& binding{ _bindings[effect.GetComponentHandle().serial] };
				if (binding.slot < 0)
				{
					binding.entityRaw = state.entityRaw;
					binding.slot = slot;
					_feature.AddEffectRef(state.entityRaw);
				}
				PostProcessSnapshot& layer{ _feature.LayerFor(state.entityRaw) };
				if (effect.IsActive())
				{
					effect.ApplyTo(layer); // Override フラグ込みの値を代入(合成は解決時)
				}
				else
				{
					layer.ResetSlot(slot); // active=false = 何も主張しない(既定値・フラグなし)
				}
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					_feature.LayerFor(it->second.entityRaw).ResetSlot(it->second.slot);
					_feature.ReleaseEffectRef(it->second.entityRaw);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, binding] : _bindings)
				{
					_feature.LayerFor(binding.entityRaw).ResetSlot(binding.slot);
					_feature.ReleaseEffectRef(binding.entityRaw);
				}
				_bindings.clear();
			}

		private:
			struct Binding final
			{
				uint64_t entityRaw{ 0 };
				int32_t slot{ -1 };
			};
			PostProcessVolumeFeature& _feature;
			std::unordered_map<uint64_t, Binding> _bindings{};
		};
	}

	std::unique_ptr<IComponentRenderBinder> CreatePostProcessVolumeRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<PostProcessVolumeRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreatePostProcessCameraRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<PostProcessCameraRenderBinder>(context);
	}

	std::unique_ptr<IComponentRenderBinder> CreatePostProcessEffectRenderBinder(const RenderBindContext& context)
	{
		return std::make_unique<PostProcessEffectRenderBinder>(context);
	}
}
