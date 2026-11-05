#include <ZnEditorRuntime/ComponentEditVisualizer.h>

#include <ZnCore/Logging/Log.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnRenderCore/DebugDraw.h>

#include <algorithm>
#include <cmath>
#include <memory>

// TerrainSplineComponent のビューポート編集(ProceduralLandscape.md §13.14 = 点ごとの幅のハンドル)。
// 同じ Entity の SplineComponent の各点に、断面の左右(半幅 × 点の幅倍率)のハンドルを出し、ドラッグで `_pointWidthScale[i]` を変える。
// 点そのものの編集は SplineEditVisualizer(枠組みが型ごとに両方の Draw を呼ぶ = 点と幅のハンドルが同時に出る)。
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogTerrainSplineEdit, Info, All);

		enum class Side : uint8_t
		{
			Left = 1,
			Right = 2,
		};
		[[nodiscard]] constexpr uint64_t MakeWidthProxyId(const Side side, const uint32_t index) noexcept
		{
			return (static_cast<uint64_t>(side) << 56) | index;
		}
		[[nodiscard]] constexpr Side WidthSideOf(const uint64_t id) noexcept { return static_cast<Side>(id >> 56); }
		[[nodiscard]] constexpr uint32_t WidthIndexOf(const uint64_t id) noexcept { return static_cast<uint32_t>(id & 0xFFFFFFFFu); }

		constexpr float kWidthHandleHalfPx{ 4.0f };
		constexpr float kWidthSelectedHalfPx{ 6.0f };
		constexpr float kWidthPickPx{ 9.0f };
		constexpr float kWidthMinScale{ 0.05f };
		constexpr float kWidthMaxScale{ 50.0f };

		const LinearColor kRoadColor{ 0.95f, 0.65f, 0.25f, 1.0f };
		const LinearColor kRiverColor{ 0.35f, 0.7f, 1.0f, 1.0f };
		const LinearColor kWidthSelectedColor{ 1.0f, 0.9f, 0.2f, 1.0f };

		class TerrainSplineEditVisualizer final : public IComponentEditVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return TerrainSplineComponent::StaticTypeInfo(); }
			DebugDrawCategory Category() const override { return DebugDrawCategory::SplineGizmo; }

			void Draw(const EntityComponent& component, const WorldTransform& world, const bool isEditing,
				ComponentVisualizerDrawContext& context) override
			{
				_world = &context.GetWorld();
				const auto& terrainSpline{ static_cast<const TerrainSplineComponent&>(component) };
				const SplineComponent* spline{ FindSpline(component) };
				if (spline == nullptr)
				{
					return;
				}
				const uint32_t count{ spline->NumPoints() };
				const bool hasSelection{ isEditing && _selected && _point < count };
				const LinearColor& base{ terrainSpline.Kind() == TerrainSplineKind::River ? kRiverColor : kRoadColor };
				for (uint32_t i{ 0 }; i < count; ++i)
				{
					Vector3f center{}, right{};
					if (!Frame(terrainSpline, *spline, world, i, center, right))
					{
						continue;
					}
					const float half{ HalfWidthAt(terrainSpline, i) };
					const Vector3f left{ center - right * half };
					const Vector3f rightPos{ center + right * half };
					context.Draw().Line(left, rightPos, base, 0.0f, /*depthTest*/ false);
					for (const Side side : { Side::Left, Side::Right })
					{
						const Vector3f& position{ side == Side::Left ? left : rightPos };
						const bool selected{ hasSelection && i == _point && side == _side };
						const float halfPx{ context.PixelsToWorld(position, selected ? kWidthSelectedHalfPx : kWidthHandleHalfPx) };
						if (halfPx > 0.0f)
						{
							context.Draw().Box(position, Vector3f{ halfPx, halfPx, halfPx }, Quaternion::Identity,
								selected ? kWidthSelectedColor : base, 0.0f, /*depthTest*/ false);
						}
						context.AddPointProxy(position, kWidthPickPx, MakeWidthProxyId(side, i));
					}
				}
			}

			ComponentVisualizerReply HandleClick(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerClick& click) override
			{
				(void)world;
				const SplineComponent* spline{ FindSpline(component) };
				const uint32_t index{ WidthIndexOf(click.proxyId) };
				if (spline == nullptr || index >= spline->NumPoints())
				{
					return ComponentVisualizerReply::Unhandled;
				}
				_selected = true;
				_point = index;
				_side = WidthSideOf(click.proxyId);
				return ComponentVisualizerReply::Handled;
			}

			bool GetWidgetTransform(const EntityComponent& component, const WorldTransform& world,
				WorldTransform& outWidget) const override
			{
				const auto& terrainSpline{ static_cast<const TerrainSplineComponent&>(component) };
				const SplineComponent* spline{ FindSpline(component) };
				if (spline == nullptr || !_selected || _point >= spline->NumPoints())
				{
					return false;
				}
				Vector3f center{}, right{};
				if (!Frame(terrainSpline, *spline, world, _point, center, right))
				{
					return false;
				}
				const float half{ HalfWidthAt(terrainSpline, _point) };
				outWidget.translation = center + right * (_side == Side::Left ? -half : half);
				// ギズモの X 軸 = 断面の幅方向(右)。Y = 上(Y 軸回りの回転 θ: X → (cos θ, 0, −sin θ) = right)。
				outWidget.rotation = Quaternion::FromRotationY(std::atan2(-right.GetZ(), right.GetX()));
				outWidget.scale = Vector3f{ 1.0f, 1.0f, 1.0f };
				return true;
			}

			bool HandleInputDelta(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerDelta& delta) override
			{
				auto& terrainSpline{ static_cast<TerrainSplineComponent&>(component) };
				const SplineComponent* spline{ FindSpline(component) };
				if (spline == nullptr || !_selected || _point >= spline->NumPoints() || delta.mode != GizmoMode::Translate)
				{
					return false;
				}
				Vector3f center{}, right{};
				if (!Frame(terrainSpline, *spline, world, _point, center, right))
				{
					return false;
				}
				// 幅方向の成分だけ(左のハンドルは外向き = −right)。
				const float outward{ Vector3f::Dot(delta.translation, right) * (_side == Side::Left ? -1.0f : 1.0f) };
				if (std::abs(outward) < 1.0e-6f)
				{
					return false;
				}
				const float baseHalf{ (std::max)(terrainSpline.HalfWidth(), 1.0e-3f) };
				const float newHalf{ (std::max)(HalfWidthAt(terrainSpline, _point) + outward, baseHalf * kWidthMinScale) };
				const float scale{ std::clamp(newHalf / baseHalf, kWidthMinScale, kWidthMaxScale) };
				terrainSpline.SetPointWidthScaleAt(_point, scale, spline->NumPoints());
				return true;
			}

			void EndEditing() override { _selected = false; }

		private:
			[[nodiscard]] const SplineComponent* FindSpline(const EntityComponent& component) const
			{
				if (_world == nullptr)
				{
					return nullptr;
				}
				Entity* entity{ _world->GetEntity(component.GetOwner()) };
				return entity != nullptr ? entity->FindComponentByType<SplineComponent>() : nullptr;
			}

			/** 点 i の半幅(半幅 × 点の幅倍率。倍率が無い / 0 以下 = 1)。 */
			[[nodiscard]] static float HalfWidthAt(const TerrainSplineComponent& terrainSpline, const uint32_t index)
			{
				const TArray<float>& scales{ terrainSpline.PointWidthScale() };
				const float scale{ static_cast<int32_t>(index) < scales.Num() && scales[static_cast<int32_t>(index)] > 0.0f
					? scales[static_cast<int32_t>(index)] : 1.0f };
				return (std::max)(terrainSpline.HalfWidth() * scale, 0.0f);
			}

			/** 点 i の断面の中心(ワールド)と右方向(XZ・単位)。 */
			[[nodiscard]] static bool Frame(const TerrainSplineComponent&, const SplineComponent& spline, const WorldTransform& world,
				const uint32_t index, Vector3f& outCenter, Vector3f& outRight)
			{
				(void)world;
				const float key{ static_cast<float>(index) };
				outCenter = spline.GetLocationAtKey(key, SplineSpace::World);
				const Vector3f dir{ spline.GetDirectionAtKey(key, SplineSpace::World) };
				float fx{ dir.GetX() }, fz{ dir.GetZ() };
				const float len{ std::sqrt(fx * fx + fz * fz) };
				if (len < 1.0e-6f)
				{
					fx = 1.0f;
					fz = 0.0f;
				}
				else
				{
					fx /= len;
					fz /= len;
				}
				outRight = Vector3f{ fz, 0.0f, -fx };
				return true;
			}

			World* _world{ nullptr }; // Draw の文脈から(同じ Entity の SplineComponent を引くため)
			bool _selected{ false };
			uint32_t _point{ 0 };
			Side _side{ Side::Right };
		};
	}

	std::unique_ptr<IComponentEditVisualizer> CreateTerrainSplineEditVisualizer()
	{
		return std::make_unique<TerrainSplineEditVisualizer>();
	}
}
