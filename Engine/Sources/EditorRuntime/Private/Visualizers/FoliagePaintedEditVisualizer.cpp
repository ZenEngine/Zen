#include <ZnEditorRuntime/ComponentEditVisualizer.h>

#include <ZnCore/Logging/Log.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnRenderCore/DebugDraw.h>

#include <algorithm>
#include <cmath>
#include <memory>

// FoliagePaintedComponent(ペイント植生)のビューポート編集(ProceduralLandscape.md §13.9 = UE Foliage Mode の個体選択に相当)。
// 個体 = _instanceData の {x, y, z, yaw, scale}(ワールド)。カメラの近くの個体だけハンドルを出し、選んだ個体をギズモで動かす/回す/拡縮する。
// Delete = 消す。Ctrl+当たりの無いクリック = その場所に 1 個置く(枠組みが物理クエリ層へレイを落とす)。
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogFoliageEdit, Info, All);

		constexpr float kFoliageHandleHalfPx{ 3.0f };
		constexpr float kFoliageSelectedHalfPx{ 6.0f };
		constexpr float kFoliagePickPx{ 8.0f };
		constexpr float kFoliageMaxHandleDistance{ 80.0f };  // これより遠い個体はハンドルを出さない(数千個の当たりを積まない)
		constexpr uint32_t kFoliageMaxHandles{ 2048 };
		const LinearColor kFoliageColor{ 0.5f, 0.95f, 0.4f, 1.0f };
		const LinearColor kFoliageSelectedColor{ 1.0f, 0.9f, 0.2f, 1.0f };

		class FoliagePaintedEditVisualizer final : public IComponentEditVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return FoliagePaintedComponent::StaticTypeInfo(); }
			DebugDrawCategory Category() const override { return DebugDrawCategory::SplineGizmo; }

			void Draw(const EntityComponent& component, const WorldTransform& world, const bool isEditing,
				ComponentVisualizerDrawContext& context) override
			{
				(void)world;
				const auto& foliage{ static_cast<const FoliagePaintedComponent&>(component) };
				const TArray<float>& data{ foliage.InstanceData() };
				const int32_t count{ foliage.InstanceCount() };
				const Vector3f eye{ context.View().cameraPos };
				uint32_t drawn{ 0 };
				for (int32_t i = 0; i < count && drawn < kFoliageMaxHandles; ++i)
				{
					const Vector3f position{ data[i * 5], data[i * 5 + 1], data[i * 5 + 2] };
					const bool selected{ isEditing && _selected && _index == i };
					if (!selected && (position - eye).Length() > kFoliageMaxHandleDistance)
					{
						continue;
					}
					const float half{ context.PixelsToWorld(position, selected ? kFoliageSelectedHalfPx : kFoliageHandleHalfPx) };
					if (half > 0.0f)
					{
						context.Draw().Box(position, Vector3f{ half, half, half }, Quaternion::Identity, selected ? kFoliageSelectedColor : kFoliageColor, 0.0f, /*depthTest*/ false);
					}
					if (selected)
					{
						// 向き(yaw)と大きさの目安: 前方向の線(scale × 1 m)。
						const float yaw{ data[i * 5 + 3] }, scale{ data[i * 5 + 4] };
						const Vector3f forward{ std::cos(yaw), 0.0f, -std::sin(yaw) };
						context.Draw().Line(position, position + forward * (std::max)(scale, 0.05f), kFoliageSelectedColor, 0.0f, false);
					}
					context.AddPointProxy(position, kFoliagePickPx, static_cast<uint64_t>(i));
					++drawn;
				}
			}

			ComponentVisualizerReply HandleClick(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerClick& click) override
			{
				(void)world;
				const auto& foliage{ static_cast<const FoliagePaintedComponent&>(component) };
				const int32_t index{ static_cast<int32_t>(click.proxyId & 0xFFFFFFFFu) };
				if (index < 0 || index >= foliage.InstanceCount())
				{
					return ComponentVisualizerReply::Unhandled;
				}
				_selected = true;
				_index = index;
				return ComponentVisualizerReply::Handled;
			}

			ComponentVisualizerReply HandleWorldClick(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerWorldClick& click) override
			{
				(void)world;
				if (!click.ctrl || !click.hasHit)
				{
					return ComponentVisualizerReply::Unhandled;
				}
				auto& foliage{ static_cast<FoliagePaintedComponent&>(component) };
				// 選んでいる個体の向き/大きさを引き継いで置く(無ければ 0 / 1)。
				float yaw{ 0.0f }, scale{ 1.0f };
				if (_selected && _index < foliage.InstanceCount())
				{
					yaw = foliage.InstanceData()[_index * 5 + 3];
					scale = foliage.InstanceData()[_index * 5 + 4];
				}
				foliage.AddInstance(click.hitPosition.GetX(), click.hitPosition.GetY(), click.hitPosition.GetZ(), yaw, scale);
				_selected = true;
				_index = foliage.InstanceCount() - 1;
				ZEN_LOG(LogFoliageEdit, Info, u8"[Foliage] クリックで個体を追加: index={Index} world=({X}, {Y}, {Z})", _index,
					click.hitPosition.GetX(), click.hitPosition.GetY(), click.hitPosition.GetZ());
				return ComponentVisualizerReply::Modified;
			}

			bool GetWidgetTransform(const EntityComponent& component, const WorldTransform& world,
				WorldTransform& outWidget) const override
			{
				(void)world;
				const auto& foliage{ static_cast<const FoliagePaintedComponent&>(component) };
				if (!_selected || _index >= foliage.InstanceCount())
				{
					return false;
				}
				const TArray<float>& data{ foliage.InstanceData() };
				outWidget.translation = Vector3f{ data[_index * 5], data[_index * 5 + 1], data[_index * 5 + 2] };
				outWidget.rotation = Quaternion::FromRotationY(data[_index * 5 + 3]);
				outWidget.scale = Vector3f{ 1.0f, 1.0f, 1.0f };
				return true;
			}

			bool HandleInputDelta(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerDelta& delta) override
			{
				(void)world;
				auto& foliage{ static_cast<FoliagePaintedComponent&>(component) };
				if (!_selected || _index >= foliage.InstanceCount())
				{
					return false;
				}
				const TArray<float>& data{ foliage.InstanceData() };
				float x{ data[_index * 5] }, y{ data[_index * 5 + 1] }, z{ data[_index * 5 + 2] };
				float yaw{ data[_index * 5 + 3] }, scale{ data[_index * 5 + 4] };
				switch (delta.mode)
				{
				case GizmoMode::Translate:
					x += delta.translation.GetX();
					y += delta.translation.GetY();
					z += delta.translation.GetZ();
					break;
				case GizmoMode::Rotate:
				{
					// 回転差の Y 成分だけ(個体は yaw しか持たない)。前方向ベクトルを回して角度を取り直す。
					const Vector3f forward{ std::cos(yaw), 0.0f, -std::sin(yaw) };
					const Vector3f rotated{ delta.rotation.RotateVector(forward) };
					yaw = std::atan2(-rotated.GetZ(), rotated.GetX());
					break;
				}
				case GizmoMode::Scale:
				{
					// 一様スケール: 3 軸の倍率の幾何平均(1 軸だけ引いても効く)。
					const float k{ std::cbrt((std::max)(delta.scale.GetX() * delta.scale.GetY() * delta.scale.GetZ(), 1.0e-6f)) };
					scale = (std::max)(scale * k, 0.01f);
					break;
				}
				case GizmoMode::Select:
					return false;
				}
				foliage.WriteInstance(_index, x, y, z, yaw, scale);
				return true;
			}

			ComponentVisualizerReply HandleKey(EntityComponent& component, const WorldTransform& world, const Key key) override
			{
				(void)world;
				auto& foliage{ static_cast<FoliagePaintedComponent&>(component) };
				if (key != Key::Delete || !_selected || _index >= foliage.InstanceCount())
				{
					return ComponentVisualizerReply::Unhandled;
				}
				foliage.EraseInstance(_index);
				if (foliage.InstanceCount() == 0)
				{
					_selected = false;
				}
				else
				{
					_index = (std::min)(_index, foliage.InstanceCount() - 1);
				}
				return ComponentVisualizerReply::Modified;
			}

			void EndEditing() override { _selected = false; }

		private:
			bool _selected{ false };
			int32_t _index{ 0 };
		};
	}

	std::unique_ptr<IComponentEditVisualizer> CreateFoliagePaintedEditVisualizer()
	{
		return std::make_unique<FoliagePaintedEditVisualizer>();
	}
}
