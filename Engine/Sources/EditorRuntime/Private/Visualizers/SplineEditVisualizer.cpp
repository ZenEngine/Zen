#include <ZnEditorRuntime/ComponentEditVisualizer.h>

#include <ZnCore/Logging/Log.h>
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Components/TerrainSplineComponent.h>
#include <ZnEngine/Components/FoliagePaintedComponent.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnRenderCore/DebugDrawCategory.h>
#include <ZnEngine/Spline/SplineCurve.h>
#include <ZnEngine/Spline/SplinePoint.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>

#include <cmath>
#include <memory>
#include <cstdint>

// SplineComponent のビューポート編集(Docs/Design/Spline.md §5)。枠組みの上の 1 型ぶんの実装 = プラグインが書くものと同じ形。
namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSplineEdit, Info, All);

		// 当たりの id = 上位 8bit が種類、下位が番号(点 / 折れ線の刻み)。
		enum class ProxyKind : uint8_t
		{
			Point = 1,
			ArriveTangent = 2,
			LeaveTangent = 3,
			Segment = 4,
		};
		[[nodiscard]] constexpr uint64_t MakeProxyId(const ProxyKind kind, const uint32_t index) noexcept
		{
			return (static_cast<uint64_t>(kind) << 56) | index;
		}
		[[nodiscard]] constexpr ProxyKind ProxyKindOf(const uint64_t id) noexcept { return static_cast<ProxyKind>(id >> 56); }
		[[nodiscard]] constexpr uint32_t ProxyIndexOf(const uint64_t id) noexcept { return static_cast<uint32_t>(id & 0xFFFFFFFFu); }

		// ハンドルの見た目と当たり(物理 px。DPI 倍率は文脈 / 枠組みが掛ける)。
		constexpr float kPointHalfPx{ 5.0f };
		constexpr float kSelectedPointHalfPx{ 7.0f };
		constexpr float kTangentHalfPx{ 4.0f };
		constexpr float kHandlePickPx{ 9.0f };
		constexpr float kCurvePickPx{ 6.0f };
		constexpr uint32_t kMinPoints{ 2 }; // Delete で下回らせない点の数

		const LinearColor kPointColor{ 1.0f, 1.0f, 1.0f, 1.0f };
		const LinearColor kSplineEditVisualizerSelectedColor{ 1.0f, 0.8f, 0.1f, 1.0f };
		const LinearColor kTangentColor{ 0.35f, 0.75f, 1.0f, 1.0f };

		// Hermite の接線 ↔ ベジエの制御点(= ハンドルの先端)の距離の比。
		constexpr float kTangentHandleScale{ 1.0f / 3.0f };

		[[nodiscard]] Vector3f ToWorldPoint(const WorldTransform& world, const Vector3f& local)
		{
			return world.translation + world.rotation.RotateVector(world.scale * local);
		}

		[[nodiscard]] Vector3f ToWorldVector(const WorldTransform& world, const Vector3f& local)
		{
			return world.rotation.RotateVector(world.scale * local);
		}

		[[nodiscard]] Vector3f ToLocalVector(const WorldTransform& world, const Vector3f& value)
		{
			const Vector3f unrotated{ world.rotation.Conjugated().RotateVector(value) };
			const auto divide{ [](const float v, const float s) { return (s > 1.0e-8f || s < -1.0e-8f) ? v / s : v; } };
			return Vector3f{ divide(unrotated.GetX(), world.scale.GetX()), divide(unrotated.GetY(), world.scale.GetY()),
				divide(unrotated.GetZ(), world.scale.GetZ()) };
		}

		[[nodiscard]] Vector3f ToLocalPoint(const WorldTransform& world, const Vector3f& value)
		{
			return ToLocalVector(world, value - world.translation);
		}

		class SplineEditVisualizer final : public IComponentEditVisualizer
		{
		public:
			const TypeInfo& TargetType() const override { return SplineComponent::StaticTypeInfo(); }
			DebugDrawCategory Category() const override { return DebugDrawCategory::SplineGizmo; }

			void Draw(const EntityComponent& component, const WorldTransform& world, const bool isEditing,
				ComponentVisualizerDrawContext& context) override
			{
				const SplineCurve& curve{ static_cast<const SplineComponent&>(component).Curve() };
				const bool hasSelection{ isEditing && _selected && _point < curve.NumPoints() };
				const auto drawBox{ [&context](const Vector3f& center, const float halfPx, const LinearColor& color)
				{
					const float half{ context.PixelsToWorld(center, halfPx) };
					if (half > 0.0f)
					{
						// 深度テストなし = 地面やメッシュに埋まっても見えて掴める。
						context.Draw().Box(center, Vector3f{ half, half, half }, Quaternion::Identity, color, 0.0f, /*depthTest*/ false);
					}
				} };

				// 曲線の当たり(Ctrl+クリックで点を足す)。見えている線(SplineVisualizer)と同じ刻みの折れ線。
				constexpr uint32_t kSteps{ SplineCurve::kSamplesPerSegment };
				const uint32_t steps{ curve.NumSegments() * kSteps };
				Vector3f previous{ ToWorldPoint(world, curve.GetPositionAtKey(0.0f)) };
				for (uint32_t step{ 0 }; step < steps; ++step)
				{
					const Vector3f current{ ToWorldPoint(world, curve.GetPositionAtKey(static_cast<float>(step + 1) / static_cast<float>(kSteps))) };
					context.AddSegmentProxy(previous, current, kCurvePickPx, MakeProxyId(ProxyKind::Segment, step));
					previous = current;
				}

				for (uint32_t i{ 0 }; i < curve.NumPoints(); ++i)
				{
					const bool isSelectedPoint{ hasSelection && i == _point };
					const Vector3f position{ ToWorldPoint(world, curve.GetPositionAtPoint(i)) };
					drawBox(position, isSelectedPoint ? kSelectedPointHalfPx : kPointHalfPx,
						isSelectedPoint && _kind == ProxyKind::Point ? kSplineEditVisualizerSelectedColor : kPointColor);
					context.AddPointProxy(position, kHandlePickPx, MakeProxyId(ProxyKind::Point, i));
					if (!isSelectedPoint)
					{
						continue;
					}
					// 選んだ点だけ入/出の接線(先端 = ベジエの制御点)。
					for (const ProxyKind kind : { ProxyKind::ArriveTangent, ProxyKind::LeaveTangent })
					{
						const Vector3f tip{ HandleWorldPosition(curve, world, i, kind) };
						const LinearColor color{ _kind == kind ? kSplineEditVisualizerSelectedColor : kTangentColor };
						context.Draw().Line(position, tip, color, 0.0f, /*depthTest*/ false);
						drawBox(tip, kTangentHalfPx, color);
						context.AddPointProxy(tip, kHandlePickPx, MakeProxyId(kind, i));
					}
				}
			}

			ComponentVisualizerReply HandleClick(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerClick& click) override
			{
				auto& spline{ static_cast<SplineComponent&>(component) };
				const ProxyKind kind{ ProxyKindOf(click.proxyId) };
				const uint32_t index{ ProxyIndexOf(click.proxyId) };
				switch (kind)
				{
				case ProxyKind::Point:
				case ProxyKind::ArriveTangent:
				case ProxyKind::LeaveTangent:
					if (index >= spline.NumPoints())
					{
						return ComponentVisualizerReply::Unhandled;
					}
					Select(index, kind);
					return ComponentVisualizerReply::Handled;
				case ProxyKind::Segment:
				{
					if (!click.ctrl)
					{
						return ComponentVisualizerReply::Unhandled; // 素のクリックはエンティティの選択へ
					}
					// 当たった刻みの中の位置 → キー。その区間の後ろへ Auto の点を足して選ぶ。
					const float key{ (static_cast<float>(index) + click.segmentT) / static_cast<float>(SplineCurve::kSamplesPerSegment) };
					const uint32_t segment{ static_cast<uint32_t>(std::floor(key)) };
					SplinePoint point{};
					point.position = spline.Curve().GetPositionAtKey(key);
					point.type = SplinePointType::Auto;
					spline.InsertPoint(segment + 1, point);
					Select(segment + 1, ProxyKind::Point);
					(void)world;
					return ComponentVisualizerReply::Modified;
				}
				}
				return ComponentVisualizerReply::Unhandled;
			}

			/**
			* 当たりの無い場所への Ctrl+クリック = そこへ点を足す(Spline.md §5「クリックで描く」)。物理クエリ層の当たり(地形 / メッシュの表面)
			* に置く。点を選んでいればその次へ、選んでいなければ末尾へ(= 末尾の点を選んで地形を Ctrl+クリックしていくと道が延びる)。
			*/
			ComponentVisualizerReply HandleWorldClick(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerWorldClick& click) override
			{
				if (!click.ctrl || !click.hasHit)
				{
					return ComponentVisualizerReply::Unhandled;
				}
				auto& spline{ static_cast<SplineComponent&>(component) };
				const uint32_t count{ spline.NumPoints() };
				const uint32_t insertAt{ (_selected && _point < count) ? _point + 1 : count };
				SplinePoint point{};
				point.position = ToLocalPoint(world, click.hitPosition);
				point.type = SplinePointType::Auto;
				spline.InsertPoint(insertAt, point);
				Select(insertAt, ProxyKind::Point);
				ZEN_LOG(LogSplineEdit, Info, u8"[Spline] クリックで点を追加: index={Index} world=({X}, {Y}, {Z})", insertAt,
					click.hitPosition.GetX(), click.hitPosition.GetY(), click.hitPosition.GetZ());
				return ComponentVisualizerReply::Modified;
			}

			bool GetWidgetTransform(const EntityComponent& component, const WorldTransform& world,
				WorldTransform& outWidget) const override
			{
				const SplineCurve& curve{ static_cast<const SplineComponent&>(component).Curve() };
				if (!_selected || _point >= curve.NumPoints())
				{
					return false;
				}
				// 軸 = エンティティの回転(ギズモの Local 空間 = スプラインのローカル軸)。
				outWidget.translation = HandleWorldPosition(curve, world, _point, _kind);
				outWidget.rotation = world.rotation;
				outWidget.scale = Vector3f{ 1.0f, 1.0f, 1.0f };
				return true;
			}

			bool HandleInputDelta(EntityComponent& component, const WorldTransform& world,
				const ComponentVisualizerDelta& delta) override
			{
				auto& spline{ static_cast<SplineComponent&>(component) };
				if (!_selected || _point >= spline.NumPoints())
				{
					return false;
				}
				const SplineCurve& curve{ spline.Curve() };
				SplinePoint point{ spline.Point(_point) };
				// 手で触る接線の起点は確定済みの値(Auto は計算値)= 種類を変えても形が跳ねない。
				const Vector3f arrive{ curve.GetArriveTangentAtPoint(_point) };
				const Vector3f leave{ curve.GetLeaveTangentAtPoint(_point) };

				if (_kind == ProxyKind::Point)
				{
					switch (delta.mode)
					{
					case GizmoMode::Translate:
						point.position = point.position + ToLocalVector(world, delta.translation);
						break;
					case GizmoMode::Rotate:
						// 接線を回す(ワールドで回してローカルへ戻す)。
						point.arriveTangent = ToLocalVector(world, delta.rotation.RotateVector(ToWorldVector(world, arrive)));
						point.leaveTangent = ToLocalVector(world, delta.rotation.RotateVector(ToWorldVector(world, leave)));
						MakeManual(point);
						break;
					case GizmoMode::Scale:
						// ギズモの軸 = スプラインのローカル軸なので、倍率はローカル成分へそのまま掛ける。
						point.arriveTangent = arrive * delta.scale;
						point.leaveTangent = leave * delta.scale;
						MakeManual(point);
						break;
					case GizmoMode::Select:
						return false;
					}
				}
				else
				{
					if (delta.mode != GizmoMode::Translate)
					{
						return false; // 接線の先端は位置だけ(回転/スケールは点の方で)
					}
					// 先端 = 位置 ± 接線 / 3 なので、先端を動かした分の 3 倍だけ接線が伸びる(入は向きが逆)。
					const bool isArrive{ _kind == ProxyKind::ArriveTangent };
					const Vector3f moved{ ToLocalVector(world, delta.translation) / kTangentHandleScale };
					const Vector3f tangent{ isArrive ? (arrive - moved) : (leave + moved) };
					if (point.type == SplinePointType::CurveBreak)
					{
						point.arriveTangent = isArrive ? tangent : arrive;
						point.leaveTangent = isArrive ? leave : tangent;
					}
					else
					{
						point.type = SplinePointType::Curve; // 入と出がそろって動く
						point.arriveTangent = tangent;
						point.leaveTangent = tangent;
					}
				}
				spline.SetPoint(_point, point);
				return true;
			}

			ComponentVisualizerReply HandleKey(EntityComponent& component, const WorldTransform& world, const Key key) override
			{
				(void)world;
				auto& spline{ static_cast<SplineComponent&>(component) };
				if (key != Key::Delete || !_selected || _point >= spline.NumPoints())
				{
					return ComponentVisualizerReply::Unhandled;
				}
				// 点(か接線)を選んでいる間の Delete はエンティティへ流さない(消せなくても「点を消すつもり」で押されている)。
				if (spline.NumPoints() <= kMinPoints)
				{
					ZEN_LOG(LogSplineEdit, Warning, u8"[Spline] 点が {Min} 個以下のため消せません", kMinPoints);
					return ComponentVisualizerReply::Handled;
				}
				spline.RemovePoint(_point);
				Select(_point < spline.NumPoints() ? _point : spline.NumPoints() - 1, ProxyKind::Point);
				return ComponentVisualizerReply::Modified;
			}

			void EndEditing() override { _selected = false; }

		private:
			void Select(const uint32_t point, const ProxyKind kind) noexcept
			{
				_selected = true;
				_point = point;
				_kind = kind;
			}

			/** Auto / Linear / Constant の接線を手で変えた = Curve(CurveBreak はそのまま)。 */
			static void MakeManual(SplinePoint& point) noexcept
			{
				if (point.type != SplinePointType::CurveBreak)
				{
					point.type = SplinePointType::Curve;
				}
			}

			[[nodiscard]] static Vector3f HandleWorldPosition(const SplineCurve& curve, const WorldTransform& world,
				const uint32_t point, const ProxyKind kind)
			{
				const Vector3f position{ curve.GetPositionAtPoint(point) };
				switch (kind)
				{
				case ProxyKind::ArriveTangent:
					return ToWorldPoint(world, position - curve.GetArriveTangentAtPoint(point) * kTangentHandleScale);
				case ProxyKind::LeaveTangent:
					return ToWorldPoint(world, position + curve.GetLeaveTangentAtPoint(point) * kTangentHandleScale);
				default:
					return ToWorldPoint(world, position);
				}
			}

			// サブ選択(編集中の個体についての。枠組みが個体を切り替えるときに EndEditing で捨てる)。
			bool _selected{ false };
			uint32_t _point{ 0 };
			ProxyKind _kind{ ProxyKind::Point };
		};
	}

	std::unique_ptr<IComponentEditVisualizer> CreateTerrainSplineEditVisualizer(); // Visualizers/TerrainSplineEditVisualizer.cpp
	std::unique_ptr<IComponentEditVisualizer> CreateFoliagePaintedEditVisualizer(); // Visualizers/FoliagePaintedEditVisualizer.cpp

	void RegisterEngineComponentEditVisualizers()
	{
		// プラグインが先に(StartupModule で)同じ型を登録していたら、そちらを残す(標準は上書きしない)。
		ComponentEditVisualizerRegistry& registry{ ComponentEditVisualizerRegistry::Get() };
		if (registry.Find(SplineComponent::StaticTypeInfo()) == nullptr)
		{
			registry.Register(std::make_unique<SplineEditVisualizer>());
		}
		if (registry.Find(TerrainSplineComponent::StaticTypeInfo()) == nullptr)
		{
			registry.Register(CreateTerrainSplineEditVisualizer()); // 点ごとの幅のハンドル(§13.14)
		}
		if (registry.Find(FoliagePaintedComponent::StaticTypeInfo()) == nullptr)
		{
			registry.Register(CreateFoliagePaintedEditVisualizer()); // ペイント植生の個体を選ぶ/動かす/消す/置く(§13.9)
		}
	}
}
