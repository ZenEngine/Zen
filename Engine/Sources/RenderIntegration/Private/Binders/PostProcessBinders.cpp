// ポストプロセス(Volume / カメラ / Effect)の binder(Docs/Design/PostProcessRegistry.md §6)。
// 3 系統とも同じ Entity 単位のレコード(RenderScene の PostProcessVolumeFeature)へ書く。紐づけは「同じ Entity」だけ:
//   PostProcessVolume と同居 → その Volume のレイヤ / CameraComponent と同居 → そのカメラのレイヤ。
// Effect 自身は「どちら用か」を持たない。core が Entity 単位で再同期するので、3 つの binder の呼ばれる順に依存しない(全て upsert)。
// **feature を呼ばない**(コマンド。RenderThread_WorldPartition_FastGeo_Review.md §7-7): PostProcessVolumeFeature の書き手を
// コマンドで積む。鍵は entity の raw(ID の採番は要らない)。同じ鍵を同じ同期点の中で「積む → 外す」ことがあるが、
// コマンドは積んだ順に適用されるので、そのまま成り立つ。
#include "BinderCommon.h"
#include <ZnRenderIntegration/PostProcess/PostProcessEffectComponent.h>
#include <ZnRenderer/PostProcess/PostProcessVolumeFeature.h> // PostProcessVolumeDesc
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
			explicit PostProcessVolumeRenderBinder(const RenderBindContext& context) : _context{ context } {}
			~PostProcessVolumeRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return PostProcessVolume::StaticTypeInfo(); }

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const PostProcessVolume& volume{ *Cast<PostProcessVolume>(&base) };
				_entities[volume.GetComponentHandle().serial] = state.entityRaw;
				_context.commands.Push<u8"PostProcess.UpsertVolume">(&PostProcessVolumeFeature::UpsertVolume, state.entityRaw,
					MakeVolumeDesc(volume, state));
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _entities.find(componentHandle.serial) }; it != _entities.end())
				{
					_context.commands.Push<u8"PostProcess.RemoveVolume">(&PostProcessVolumeFeature::RemoveVolume, it->second);
					_entities.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, entityRaw] : _entities)
				{
					_context.commands.Push<u8"PostProcess.RemoveVolume">(&PostProcessVolumeFeature::RemoveVolume, entityRaw);
				}
				_entities.clear();
			}

		private:
			const RenderBindContext& _context;
			std::unordered_map<uint64_t, uint64_t> _entities{}; // ComponentHandle → entityRaw
		};

		class PostProcessCameraRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PostProcessCameraRenderBinder(const RenderBindContext& context) : _context{ context } {}
			~PostProcessCameraRenderBinder() override { ReleaseAll(); }

			[[nodiscard]] const TypeInfo& ComponentType() const noexcept override { return CameraComponent::StaticTypeInfo(); }

			[[nodiscard]] ComponentSyncResult Sync(EntityComponent& base, const EntityRenderState& state, ChangeKind /*kind*/) override
			{
				const CameraComponent& camera{ *Cast<CameraComponent>(&base) };
				_entities[camera.GetComponentHandle().serial] = state.entityRaw;
				_context.commands.Push<u8"PostProcess.UpsertCamera">(&PostProcessVolumeFeature::UpsertCamera, state.entityRaw,
					camera.GetPostProcessWeight());
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _entities.find(componentHandle.serial) }; it != _entities.end())
				{
					_context.commands.Push<u8"PostProcess.RemoveCamera">(&PostProcessVolumeFeature::RemoveCamera, it->second);
					_entities.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, entityRaw] : _entities)
				{
					_context.commands.Push<u8"PostProcess.RemoveCamera">(&PostProcessVolumeFeature::RemoveCamera, entityRaw);
				}
				_entities.clear();
			}

		private:
			const RenderBindContext& _context;
			std::unordered_map<uint64_t, uint64_t> _entities{};
		};

		/**
		* 全 Effect(基底で受ける = BloomEffect 等の派生と、プラグインの Effect も同じ binder)。
		* Entity ごとのレイヤ(その Entity の Effect 群の値)の**写しをゲーム側に持つ**: Effect は写しへ書き(ApplyTo は Snapshot へ
		* 直接書く作り)、変わったレイヤの写しをコマンドで送る。描画側のレイヤは、適用の時に丸ごと置き換わる。
		*/
		class PostProcessEffectRenderBinder final : public IComponentRenderBinder
		{
		public:
			explicit PostProcessEffectRenderBinder(const RenderBindContext& context) : _context{ context } {}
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
				EntityLayer& entityLayer{ _layers[state.entityRaw] }; // 無ければ作る(全 slot 既定値)
				if (binding.slot < 0)
				{
					binding.entityRaw = state.entityRaw;
					binding.slot = slot;
					++entityLayer.effectCount;
				}
				if (effect.IsActive())
				{
					effect.ApplyTo(entityLayer.layer); // Override フラグ込みの値を代入(合成は解決時)
				}
				else
				{
					entityLayer.layer.ResetSlot(slot); // active=false = 何も主張しない(既定値・フラグなし)
				}
				EmitLayer(state.entityRaw, entityLayer.layer);
				return ComponentSyncResult::Tracked;
			}

			void Release(const ComponentHandle componentHandle) override
			{
				if (const auto it{ _bindings.find(componentHandle.serial) }; it != _bindings.end())
				{
					ReleaseEffect(it->second);
					_bindings.erase(it);
				}
			}

			void ReleaseAll() override
			{
				for (const auto& [serial, binding] : _bindings)
				{
					ReleaseEffect(binding);
				}
				_bindings.clear();
			}

		private:
			struct Binding final
			{
				uint64_t entityRaw{ 0 };
				int32_t slot{ -1 };
			};
			/** Entity 1 つのレイヤの写し(ゲーム側)と、そこへ書いている Effect の数。 */
			struct EntityLayer final
			{
				PostProcessSnapshot layer{};
				uint32_t effectCount{ 0 };
			};

			/**
			* その Entity のレイヤを、今の値そのものとして積む(写しを 1 つ作って、コマンドに持たせる)。
			* 同じ同期点で同じ Entity の Effect が N 個同期されると、写しも N 個積まれる(最後の 1 つが残る。Effect は Entity に数個)。
			*/
			void EmitLayer(const uint64_t entityRaw, const PostProcessSnapshot& layer)
			{
				PostProcessSnapshot copy{};
				copy.CopyFrom(layer);
				_context.commands.Push<u8"PostProcess.SetEffectLayer">(&PostProcessVolumeFeature::SetEffectLayer, entityRaw, std::move(copy));
			}

			/** Effect 1 つを外す: 写しの slot を既定へ戻し、最後の 1 つならレイヤごと外す。 */
			void ReleaseEffect(const Binding& binding)
			{
				const auto it{ _layers.find(binding.entityRaw) };
				if (it == _layers.end())
				{
					return;
				}
				it->second.layer.ResetSlot(binding.slot);
				if (it->second.effectCount > 0)
				{
					--it->second.effectCount;
				}
				if (it->second.effectCount == 0)
				{
					_context.commands.Push<u8"PostProcess.RemoveEffectLayer">(&PostProcessVolumeFeature::RemoveEffectLayer, binding.entityRaw);
					_layers.erase(it);
				}
				else
				{
					EmitLayer(binding.entityRaw, it->second.layer);
				}
			}

			const RenderBindContext& _context;
			std::unordered_map<uint64_t, Binding> _bindings{};
			std::unordered_map<uint64_t, EntityLayer> _layers{}; // entityRaw → レイヤの写し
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
