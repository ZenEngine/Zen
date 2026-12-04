#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnEngine/Components/ReflectionProbeComponent.h>
#include <ZnEngine/Components/DecalComponent.h>
#include <ZnEngine/Components/PointLightComponent.h>
#include <ZnEngine/Components/SpotLightComponent.h>
#include <ZnEngine/Components/BoxColliderComponent.h>
#include <ZnEngine/Components/SphereColliderComponent.h>
#include <ZnEngine/Components/CapsuleColliderComponent.h>
#include <ZnEngine/Components/MeshColliderComponent.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Components/PlayerStartComponent.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainPatchComponent.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Debug/CollisionDebugDraw.h>
#include <ZnEngine/Entity/World.h> // MeshCollider の形状ソース解決(同エンティティの StaticMesh)
#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Math/Quaternion.h>
#include <cmath>
#include <memory>

// エンジン標準のコンポーネント可視化(配置ギズモ)。1 型 = 1 クラス + 型別トグル CVar(viz.<名前>)。
// component のプロパティと world transform だけを読む(描画側の状態には依存しない)契約。
namespace zen
{
	namespace
	{
		// ギズモの系統色(選択強調は Emphasize が掛ける。LinearColor は literal 型でないので const)。
		const LinearColor kProbeColor{ 0.15f, 0.9f, 1.0f, 1.0f };   // シアン
		const LinearColor kLightColor{ 1.0f, 0.9f, 0.3f, 1.0f };    // 黄
		const LinearColor kColliderColor{ 0.3f, 1.0f, 0.4f, 1.0f }; // 緑
		const LinearColor kDecalColor{ 1.0f, 0.45f, 0.85f, 1.0f };  // マゼンタ
		const LinearColor kPlayerStartColor{ 0.4f, 0.6f, 1.0f, 1.0f }; // 青
		const LinearColor kSplineColor{ 1.0f, 0.55f, 0.15f, 1.0f };    // 橙

		// 選択中は明るく(強調)、非選択(viz.Mode 2 の全表示)は落ち着いた色。
		[[nodiscard]] LinearColor Emphasize(const LinearColor& base, const bool selected)
		{
			return selected
				? LinearColor{ base.GetR(), base.GetG(), base.GetB(), 1.0f }
				: LinearColor{ base.GetR() * 0.45f, base.GetG() * 0.45f, base.GetB() * 0.45f, 1.0f };
		}

		//------------------------------------------------------------------
		// ReflectionProbe: 影響境界(Sphere/Box)+ transition 内枠 + キャプチャ点十字
		//------------------------------------------------------------------
		static CVarInt GCVarVizReflectionProbe(u8"viz.ReflectionProbe", 1,
			u8"反射プローブの影響範囲を表示(viz.Mode でゲート): 0=Off 1=On");

		class ReflectionProbeVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return ReflectionProbeComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizReflectionProbe.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::ReflectionProbeGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::SelectedOnly; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& probe{ static_cast<const ReflectionProbeComponent&>(component) };
				const LinearColor outer{ Emphasize(kProbeColor, selected) };
				const LinearColor inner{ outer.GetR() * 0.4f, outer.GetG() * 0.4f, outer.GetB() * 0.4f, 1.0f };
				const float transition{ probe.GetTransitionDistance() };

				if (probe.GetShape() == ReflectionProbeShape::Sphere)
				{
					draw.Sphere(transform.translation, probe.GetInfluenceRadius(), outer);
					if (probe.GetInfluenceRadius() - transition > 0.0f)
					{
						draw.Sphere(transform.translation, probe.GetInfluenceRadius() - transition, inner);
					}
				}
				else
				{
					const Vector3f& extents{ probe.GetBoxExtents() };
					draw.Box(transform.translation, extents, transform.rotation, outer);
					const Vector3f innerExtents{
						extents.GetX() - transition, extents.GetY() - transition, extents.GetZ() - transition };
					if (innerExtents.GetX() > 0.0f && innerExtents.GetY() > 0.0f && innerExtents.GetZ() > 0.0f)
					{
						draw.Box(transform.translation, innerExtents, transform.rotation, inner);
					}
				}

				// キャプチャ点(オフセット時のみ小さな十字)。
				if (probe.GetCaptureOffset().LengthSquared() > 1e-6f)
				{
					const Vector3f capture{ transform.translation
						+ transform.rotation.RotateVector(probe.GetCaptureOffset()) };
					draw.Line(capture - Vector3f{ 0.2f, 0.0f, 0.0f }, capture + Vector3f{ 0.2f, 0.0f, 0.0f }, outer);
					draw.Line(capture - Vector3f{ 0.0f, 0.2f, 0.0f }, capture + Vector3f{ 0.0f, 0.2f, 0.0f }, outer);
					draw.Line(capture - Vector3f{ 0.0f, 0.0f, 0.2f }, capture + Vector3f{ 0.0f, 0.0f, 0.2f }, outer);
				}
			}
		};

		//------------------------------------------------------------------
		// Decal: 投影ボックス外枠 + エッジフェード内枠 + 投影方向矢印(ローカル -Z)
		//------------------------------------------------------------------
		static CVarInt GCVarVizDecal(u8"viz.Decal", 1,
			u8"デカールの投影ボックスを表示(viz.Mode でゲート): 0=Off 1=On");

		class DecalVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return DecalComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizDecal.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::DecalGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::SelectedOnly; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& decal{ static_cast<const DecalComponent&>(component) };
				const LinearColor outer{ Emphasize(kDecalColor, selected) };
				const LinearColor inner{ outer.GetR() * 0.4f, outer.GetG() * 0.4f, outer.GetB() * 0.4f, 1.0f };
				const Vector3f& extents{ decal.GetExtents() };

				draw.Box(transform.translation, extents, transform.rotation, outer);
				const float fade{ decal.GetEdgeFade() };
				const Vector3f innerExtents{
					extents.GetX() - fade, extents.GetY() - fade, extents.GetZ() - fade };
				if (innerExtents.GetX() > 0.0f && innerExtents.GetY() > 0.0f && innerExtents.GetZ() > 0.0f)
				{
					draw.Box(transform.translation, innerExtents, transform.rotation, inner);
				}

				// 投影方向(ローカル -Z)。ボックス中心 → -Z 面の少し先へ矢印。
				const Vector3f direction{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
				draw.Arrow(transform.translation,
					transform.translation + direction * (extents.GetZ() * 1.25f), outer);
			}
		};

		//------------------------------------------------------------------
		// 地形ボリューム(TerrainPatchComponent。ProceduralLandscape.md §13.15): 足跡(楕円 / 角丸矩形)の外縁と減衰帯の内縁を
		// Entity の高さに描く(cook の TerrainPatchWeight と同じ形。高さは足跡なので使わない)。
		//------------------------------------------------------------------
		static CVarInt GCVarVizTerrainVolume(u8"viz.TerrainVolume", 1,
			u8"地形ボリュームの足跡を表示: 0=Off 1=On");

		class TerrainPatchVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return TerrainPatchComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizTerrainVolume.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::TerrainVolumeGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform, const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& patch{ static_cast<const TerrainPatchComponent&>(component) };
				const LinearColor outer{ Emphasize(kSplineColor, selected) };
				const LinearColor inner{ outer.GetR() * 0.5f, outer.GetG() * 0.5f, outer.GetB() * 0.5f, 1.0f };
				const float hx{ (std::max)(patch.HalfSizeX() * std::abs(transform.scale.GetX()), 0.01f) };
				const float hz{ (std::max)(patch.HalfSizeZ() * std::abs(transform.scale.GetZ()), 0.01f) };
				const float falloff{ (std::clamp)(patch.Falloff(), 0.0f, 1.0f) };
				const Vector3f axisX{ transform.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
				const Vector3f axisZ{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
				const auto outline{ [&](const float scaleFactor, const LinearColor& color)
				{
					constexpr uint32_t kSteps{ 48 };
					Vector3f previous{};
					for (uint32_t i = 0; i <= kSteps; ++i)
					{
						const float t{ static_cast<float>(i) / static_cast<float>(kSteps) * 6.28318530718f };
						float lx{ std::cos(t) }, lz{ std::sin(t) };
						if (patch.Shape() == TerrainVolumeShape::RoundedRect)
						{
							// 角丸矩形: 単位正方形の輪郭を角半径で丸める(cook の SDF と同じ寸法規則)。
							const float minHalf{ (std::min)(hx, hz) };
							const float r{ (std::clamp)(patch.CornerRadius(), 0.0f, minHalf) };
							const float sx{ lx >= 0.0f ? 1.0f : -1.0f }, sz{ lz >= 0.0f ? 1.0f : -1.0f };
							const float ax{ std::abs(lx) }, az{ std::abs(lz) };
							const float m{ (std::max)(ax, az) };
							const float px{ ax / m }, pz{ az / m }; // 正方形の輪郭上
							const float cx{ (hx - r) / hx }, cz{ (hz - r) / hz };
							// 角: 円弧(半径 r)。辺: そのまま。
							const float ex{ px * hx }, ez{ pz * hz };
							float ox{ ex }, oz{ ez };
							if (ex > hx - r && ez > hz - r)
							{
								const float ang{ std::atan2(ez - (hz - r), ex - (hx - r)) };
								ox = (hx - r) + std::cos(ang) * r;
								oz = (hz - r) + std::sin(ang) * r;
							}
							lx = sx * ox / hx;
							lz = sz * oz / hz;
							(void)cx; (void)cz;
						}
						const Vector3f point{ transform.translation + axisX * (lx * hx * scaleFactor) + axisZ * (lz * hz * scaleFactor) };
						if (i > 0)
						{
							// 選択中は深度を無視(Entity の Y は地形の下/上どちらにもなる = 埋まっても見える)。
							// 非選択は深度付き(全個体を出すので、地形越しに透けて画面を埋めない)。
							draw.Line(previous, point, color, 0.0f, /*depthTest*/ !selected);
						}
						previous = point;
					}
				} };
				outline(1.0f, outer);
				if (falloff > 0.0f && falloff < 1.0f)
				{
					outline(1.0f - falloff, inner);
				}
				// 中心の十字(選択の目印)。
				const float cross{ (std::min)(hx, hz) * 0.15f };
				draw.Line(transform.translation - axisX * cross, transform.translation + axisX * cross, outer, 0.0f, !selected);
				draw.Line(transform.translation - axisZ * cross, transform.translation + axisZ * cross, outer, 0.0f, !selected);
			}
		};

		//------------------------------------------------------------------
		// ライト: ポイント = 減衰半径球 / スポット = 外角コーン + 減衰距離
		//------------------------------------------------------------------
		static CVarInt GCVarVizLight(u8"viz.Light", 1,
			u8"ライトの影響範囲を表示(ポイント=減衰球 / スポット=コーン): 0=Off 1=On");

		class PointLightVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return PointLightComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizLight.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::LightGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::SelectedOnly; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& light{ static_cast<const PointLightComponent&>(component) };
				draw.Sphere(transform.translation, light.GetAttenuationRadius(),
					Emphasize(kLightColor, selected));
				if (light.GetSourceRadius() > 0.0f)
				{
					draw.Sphere(transform.translation, light.GetSourceRadius(), Emphasize(kLightColor, selected)); // 発光体
				}
			}
		};

		class SpotLightVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return SpotLightComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizLight.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::LightGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::SelectedOnly; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& light{ static_cast<const SpotLightComponent&>(component) };
				const LinearColor color{ Emphasize(kLightColor, selected) };
				const float range{ light.GetAttenuationRadius() };
				const float outerRadians{ light.GetOuterConeAngle() * (3.14159265f / 180.0f) };

				// コーン: 先端 = ライト位置、向き = forward(-Z)。底面円 + 稜線 4 本。
				const Vector3f forward{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, -1.0f }) };
				const Vector3f right{ transform.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
				const Vector3f up{ transform.rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
				const float endRadius{ std::tan(outerRadians) * range };
				const Vector3f center{ transform.translation + forward * range };

				constexpr uint32_t kSegments{ 24 };
				Vector3f previous{ center + right * endRadius };
				for (uint32_t i{ 1 }; i <= kSegments; ++i)
				{
					const float angle{ static_cast<float>(i) / kSegments * 6.2831853f };
					const Vector3f point{ center + right * (std::cos(angle) * endRadius)
						+ up * (std::sin(angle) * endRadius) };
					draw.Line(previous, point, color);
					previous = point;
				}
				draw.Line(transform.translation, center + right * endRadius, color);
				draw.Line(transform.translation, center - right * endRadius, color);
				draw.Line(transform.translation, center + up * endRadius, color);
				draw.Line(transform.translation, center - up * endRadius, color);
			}
		};

		//------------------------------------------------------------------
		// コライダー: Box / Sphere / Capsule のワイヤ
		//------------------------------------------------------------------
		static CVarInt GCVarVizCollider(u8"viz.Collider", 1,
			u8"物理コライダーの形状を表示: 0=Off 1=On");

		class BoxColliderVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return BoxColliderComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizCollider.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::Collision; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& collider{ static_cast<const BoxColliderComponent&>(component) };
				draw.Box(transform.translation, collider.GetHalfExtents(), transform.rotation,
					Emphasize(kColliderColor, selected));
			}
		};

		class SphereColliderVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return SphereColliderComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizCollider.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::Collision; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& collider{ static_cast<const SphereColliderComponent&>(component) };
				draw.Sphere(transform.translation, collider.GetRadius(),
					Emphasize(kColliderColor, selected));
			}
		};

		class CapsuleColliderVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return CapsuleColliderComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizCollider.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::Collision; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& collider{ static_cast<const CapsuleColliderComponent&>(component) };
				const LinearColor color{ Emphasize(kColliderColor, selected) };
				const float radius{ collider.GetRadius() };
				const float halfHeight{ collider.GetHalfHeight() };
				const Vector3f axis{ transform.rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
				const Vector3f top{ transform.translation + axis * halfHeight };
				const Vector3f bottom{ transform.translation - axis * halfHeight };
				// 近似: 両端の球 + 側面 4 本(専用のカプセルワイヤは必要になったら DebugDraw へ昇格)。
				draw.Sphere(top, radius, color);
				draw.Sphere(bottom, radius, color);
				const Vector3f right{ transform.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
				const Vector3f forward{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
				draw.Line(top + right * radius, bottom + right * radius, color);
				draw.Line(top - right * radius, bottom - right * radius, color);
				draw.Line(top + forward * radius, bottom + forward * radius, color);
				draw.Line(top - forward * radius, bottom - forward * radius, color);
			}
		};

		//------------------------------------------------------------------
		// MeshCollider: 形状ソース(自身の _shapeSource か同エンティティの StaticMesh)の cooked 凸包のワイヤ
		// (無ければ complex トライメッシュ/bounds)。Collision.md D4: StaticMesh 単独は当たらないので描かない。
		//------------------------------------------------------------------
		static CVarInt GCVarVizMeshCollision(u8"viz.MeshCollision", 1,
			u8"MeshCollider のメッシュ由来コリジョン(凸包/トライメッシュ)を表示(viz.Mode でゲート): 0=Off 1=On");

		class MeshColliderVisualizer final : public IComponentVisualizer
		{
		public:
			explicit MeshColliderVisualizer(ResourceManager& resources) : _resources{ resources } {}

			const TypeInfo& TargetType() const override { return MeshColliderComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizMeshCollision.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::Collision; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& collider{ static_cast<const MeshColliderComponent&>(component) };
				if (collider.Mode() == MeshCollisionMode::None)
				{
					return;
				}
				// 形状ソース: 自身の _shapeSource が無効なら同エンティティの StaticMeshComponent。
				Guid sourceId{ collider.ShapeSource().GetResourceId() };
				if (!sourceId.IsValid())
				{
					World* world{ component.GetWorld() };
					Entity* owner{ world != nullptr ? world->GetEntity(component.GetOwner()) : nullptr };
					const StaticMeshComponent* staticMesh{ owner != nullptr
						? owner->FindComponentByType<StaticMeshComponent>() : nullptr };
					if (staticMesh == nullptr)
					{
						return;
					}
					sourceId = staticMesh->Mesh().GetResourceId();
				}
				// コンポーネントの TResourcePtr は id のみ(SceneSync/エディタ経路は SetResourceId で張る)で
				// Get() は常に null。描画 binder と同じく ResourceManager から実体を解決する。
				// SelfOnly: コリジョン形状はジオメトリのみ使う(マテリアル閉包の合流を待たない)。
				const TResourcePtr<ResStaticMesh> mesh{ _resources.TryGet<ResStaticMesh>(
					ResourceId{ sourceId }, LoadPolicy::SelfOnly) };
				if (!mesh)
				{
					return;
				}
				// complex(トライメッシュ)は描画メッシュと重なるため一段暗く区別する。
				const LinearColor hull{ Emphasize(kColliderColor, selected) };
				const LinearColor trimesh{ hull.GetR() * 0.5f, hull.GetG() * 0.5f, hull.GetB() * 0.5f, 1.0f };
				DrawStaticMeshCollision(draw, *mesh, transform, hull, trimesh);
			}

		private:
			ResourceManager& _resources;
		};
		//------------------------------------------------------------------
		// PlayerStart: 立ち位置のカプセル + 向きの矢印(engine は湧かさないので、見えるのは「地点」だけ)
		//------------------------------------------------------------------
		static CVarInt GCVarVizPlayerStart(u8"viz.PlayerStart", 1,
			u8"プレイヤー開始地点のカプセルと向き矢印を表示(viz.Mode でゲート): 0=Off 1=On");

		class PlayerStartVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return PlayerStartComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizPlayerStart.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::PlayerStartGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& start{ static_cast<const PlayerStartComponent&>(component) };
				// 無効化した地点は一段暗く残す(消すと「置いたのに見えない」になる)。
				const LinearColor base{ Emphasize(kPlayerStartColor, selected) };
				const LinearColor color{ start.IsEnabled()
					? base
					: LinearColor{ base.GetR() * 0.4f, base.GetG() * 0.4f, base.GetB() * 0.4f, 1.0f } };

				// 原点は**足元**(配置しやすい側を採る)。人ひとりぶんの立ち姿を近似する。
				constexpr float kRadius{ 0.34f };
				constexpr float kHeight{ 1.8f };
				const Vector3f up{ transform.rotation.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) };
				const Vector3f right{ transform.rotation.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
				const Vector3f forward{ transform.rotation.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
				const Vector3f bottom{ transform.translation + up * kRadius };
				const Vector3f top{ transform.translation + up * (kHeight - kRadius) };
				draw.Sphere(bottom, kRadius, color);
				draw.Sphere(top, kRadius, color);
				draw.Line(top + right * kRadius, bottom + right * kRadius, color);
				draw.Line(top - right * kRadius, bottom - right * kRadius, color);
				draw.Line(top + forward * kRadius, bottom + forward * kRadius, color);
				draw.Line(top - forward * kRadius, bottom - forward * kRadius, color);

				// 向き(TransformComponent の回転がそのまま初期の向き)を足元から前方へ。
				draw.Arrow(transform.translation, transform.translation + forward * (kRadius * 3.0f), color);
			}
		};

		//------------------------------------------------------------------
		// Spline: 曲線そのもの(区間ごとに等分した折れ線)。制御点と接線のハンドルは画面一定サイズが要るので
		// カメラを知るエディタ側(EditorRuntime の編集 visualizer = SplineEditVisualizer)が描く。
		//------------------------------------------------------------------
		static CVarInt GCVarVizSpline(u8"viz.Spline", 1,
			u8"スプラインの曲線を表示(全個体。向きの印は選択中だけ): 0=Off 1=On");

		class SplineVisualizer final : public IComponentVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return SplineComponent::StaticTypeInfo(); }
			bool IsEnabled() const override { return GCVarVizSpline.Get() != 0; }
			DebugDrawCategory Category() const override { return DebugDrawCategory::SplineGizmo; }
			ComponentVisualizerScope Scope() const override { return ComponentVisualizerScope::AllInstances; }

			void Visualize(const EntityComponent& component, const WorldTransform& transform,
				const bool selected, DebugDrawQueue& draw) const override
			{
				const auto& spline{ static_cast<const SplineComponent&>(component) };
				const SplineCurve& curve{ spline.Curve() };
				const uint32_t segments{ curve.NumSegments() };
				if (segments == 0)
				{
					return;
				}
				const LinearColor color{ Emphasize(kSplineColor, selected) };
				const auto toWorld{ [&transform](const Vector3f& local)
				{
					return transform.translation + transform.rotation.RotateVector(transform.scale * local);
				} };
				// 区間あたりの分割数は弧長表と同じ(形の見え方と距離の問い合わせが同じ解像度になる)。
				constexpr uint32_t kSteps{ SplineCurve::kSamplesPerSegment };
				Vector3f previous{ toWorld(curve.GetPositionAtKey(0.0f)) };
				for (uint32_t s{ 0 }; s < segments; ++s)
				{
					for (uint32_t j{ 1 }; j <= kSteps; ++j)
					{
						const float key{ static_cast<float>(s) + static_cast<float>(j) / static_cast<float>(kSteps) };
						const Vector3f current{ toWorld(curve.GetPositionAtKey(key)) };
						draw.Line(previous, current, color);
						previous = current;
					}
				}

				// 選択中だけ: 向きの手がかり(線 1 本では始点側も上下も分からない)。等間隔(弧長)に
				//  - 進行方向の「>」(始点 → 終点)
				//  - 上方向のひげ(緑 = ギズモの Y と同じ)。GetRotationAtKey(Local・既定の up)の +Y = API が返す回転そのもの。
				// 長さはスプラインの長さに対する割合(Engine 層はカメラを知らないので画面一定にはしない)。
				if (!selected)
				{
					return;
				}
				const float length{ curve.GetLength() };
				if (length < 1.0e-4f)
				{
					return;
				}
				constexpr float kMarkSpacing{ 2.0f }; // 目安の間隔(m)
				const float wanted{ std::round(length / kMarkSpacing) };
				const uint32_t marks{ wanted < 4.0f ? 4u : (wanted > 48.0f ? 48u : static_cast<uint32_t>(wanted)) };
				const float spacing{ length / static_cast<float>(marks) };
				const float size{ spacing * 0.3f };
				const LinearColor upColor{ 0.35f, 1.0f, 0.35f, 1.0f };
				for (uint32_t i{ 0 }; i <= marks; ++i)
				{
					// ひげは点の位置(両端を含む)、矢印は間の中点。
					const float key{ curve.GetKeyAtDistance(spacing * static_cast<float>(i)) };
					const Vector3f position{ curve.GetPositionAtKey(key) };
					const Quaternion frame{ spline.GetRotationAtKey(key) };
					draw.Line(toWorld(position),
						toWorld(position + frame.RotateVector(Vector3f{ 0.0f, 1.0f, 0.0f }) * size), upColor);
					if (i == marks)
					{
						break;
					}
					const float midKey{ curve.GetKeyAtDistance(spacing * (static_cast<float>(i) + 0.5f)) };
					const Vector3f mid{ curve.GetPositionAtKey(midKey) };
					const Quaternion midFrame{ spline.GetRotationAtKey(midKey) };
					const Vector3f forward{ midFrame.RotateVector(Vector3f{ 0.0f, 0.0f, 1.0f }) };
					const Vector3f right{ midFrame.RotateVector(Vector3f{ 1.0f, 0.0f, 0.0f }) };
					const Vector3f tip{ mid + forward * (size * 0.5f) };
					const Vector3f back{ tip - forward * (size * 0.8f) };
					draw.Line(toWorld(tip), toWorld(back + right * (size * 0.5f)), color);
					draw.Line(toWorld(tip), toWorld(back - right * (size * 0.5f)), color);
				}
			}
		};
	}

	void RegisterEngineVisualizers(ResourceManager& resources)
	{
		RegisterEngineVisualizers(WorldDebugVisualizer::Get(), resources);
	}

	void RegisterEngineVisualizers(WorldDebugVisualizer& registry, ResourceManager& resources)
	{
		registry.Register(std::make_unique<ReflectionProbeVisualizer>());
		registry.Register(std::make_unique<DecalVisualizer>());
		registry.Register(std::make_unique<TerrainPatchVisualizer>());
		registry.Register(std::make_unique<PointLightVisualizer>());
		registry.Register(std::make_unique<SpotLightVisualizer>());
		registry.Register(std::make_unique<BoxColliderVisualizer>());
		registry.Register(std::make_unique<SphereColliderVisualizer>());
		registry.Register(std::make_unique<CapsuleColliderVisualizer>());
		registry.Register(std::make_unique<MeshColliderVisualizer>(resources));
		registry.Register(std::make_unique<PlayerStartVisualizer>());
		registry.Register(std::make_unique<SplineVisualizer>());
	}
}
