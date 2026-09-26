#include <ZnEditorRuntime/SplineEditSubsystem.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Reflection/Cast.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)
#include <ZnEngine/Components/SplineComponent.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>

#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSplineEdit, Info, All);

		// ハンドルの見た目と当たり(物理 px。DPI 倍率を掛けて使う)。
		constexpr float kPointHalfPx{ 5.0f };        // 点の箱の半辺
		constexpr float kSelectedPointHalfPx{ 7.0f };
		constexpr float kTangentHalfPx{ 4.0f };      // 接線の先端の箱の半辺
		constexpr float kPickPx{ 9.0f };             // 点/接線の先端の当たり半径
		constexpr float kCurvePickPx{ 6.0f };        // Ctrl+クリックで点を足すときの曲線の当たり
		constexpr uint32_t kMinPoints{ 2 };          // Delete で下回らせない点の数

		const LinearColor kPointColor{ 1.0f, 1.0f, 1.0f, 1.0f };
		const LinearColor kSelectedColor{ 1.0f, 0.8f, 0.1f, 1.0f };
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

		[[nodiscard]] float DistanceSq2D(const float ax, const float ay, const float bx, const float by)
		{
			const float dx{ ax - bx };
			const float dy{ ay - by };
			return dx * dx + dy * dy;
		}

		[[nodiscard]] float DistancePointSegment2D(const float px, const float py, const float ax, const float ay,
			const float bx, const float by, float& outT)
		{
			const float abx{ bx - ax };
			const float aby{ by - ay };
			const float lengthSq{ abx * abx + aby * aby };
			float t{ lengthSq > 1.0e-8f ? ((px - ax) * abx + (py - ay) * aby) / lengthSq : 0.0f };
			t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
			outT = t;
			return std::sqrt(DistanceSq2D(px, py, ax + abx * t, ay + aby * t));
		}

		[[nodiscard]] SplinePointWire ToWire(const SplinePoint& point)
		{
			SplinePointWire wire{};
			wire.positionX = point.position.GetX();
			wire.positionY = point.position.GetY();
			wire.positionZ = point.position.GetZ();
			wire.arriveX = point.arriveTangent.GetX();
			wire.arriveY = point.arriveTangent.GetY();
			wire.arriveZ = point.arriveTangent.GetZ();
			wire.leaveX = point.leaveTangent.GetX();
			wire.leaveY = point.leaveTangent.GetY();
			wire.leaveZ = point.leaveTangent.GetZ();
			wire.type = static_cast<uint8_t>(point.type);
			return wire;
		}
	}

	SplineEditSubsystem::SplineEditSubsystem(EditorEngine& editor, World& world, ViewportContextRegistry& viewports,
		ViewportClientList& viewportClients, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _world{ world }
		, _viewports{ viewports }
		, _viewportClients{ viewportClients }
		, _tickScheduler{ tickScheduler }
	{
	}

	SplineEditSubsystem::~SplineEditSubsystem() = default;

	void SplineEditSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 書き戻しの送信先
		builder.Required<SceneSyncSubsystem>();  // 選択セット・id の越境変換・ギズモ対象の差し替え口
	}

	void SplineEditSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_sceneSync = &collection.GetRequired<SceneSyncSubsystem>();
		_sceneSync->SetGizmoTargetOverride(&_gizmoTarget);

		_tick.BindLambda([this](const TickInfo&) { Tick(); });
		_tick.SetGroup(TickGroup::PreRender);
		_tick.SetDebugName(u8"SplineEdit.Handles");
		_tickScheduler.Register(_tick);
	}

	void SplineEditSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_tick);
		if (_sceneSync != nullptr)
		{
			_sceneSync->SetGizmoTargetOverride(nullptr);
		}
		_sceneSync = nullptr;
		_link = nullptr;
	}

	//------------------------------------------------------------------
	// 選択
	//------------------------------------------------------------------

	bool SplineEditSubsystem::IsEntitySelected(const uint64_t entityRaw) const
	{
		if (_sceneSync == nullptr)
		{
			return false;
		}
		for (const uint64_t raw : _sceneSync->SelectedEntities())
		{
			if (raw == entityRaw)
			{
				return true;
			}
		}
		return false;
	}

	template<typename F>
	void SplineEditSubsystem::ForEachSelectedSpline(F&& fn) const
	{
		if (_sceneSync == nullptr)
		{
			return;
		}
		for (const uint64_t raw : _sceneSync->SelectedEntities())
		{
			Entity* entity{ raw != 0 ? _world.GetEntity(EntityHandle{ raw }) : nullptr };
			if (entity == nullptr)
			{
				continue;
			}
			entity->ForEachComponent([&](EntityComponent& component)
			{
				if (SplineComponent* spline{ Cast<SplineComponent>(&component) })
				{
					fn(raw, *spline);
				}
			});
		}
	}

	SplineComponent* SplineEditSubsystem::ResolveSelected() const
	{
		if (!_hasSelection || !IsEntitySelected(_selection.entity))
		{
			return nullptr;
		}
		SplineComponent* spline{ Cast<SplineComponent>(_selection.component.Resolve(_world)) };
		if (spline == nullptr || _selection.point >= spline->NumPoints())
		{
			return nullptr;
		}
		return spline;
	}

	bool SplineEditSubsystem::MakeView(const ViewportId viewport, GizmoFrameView& outView) const
	{
		const ViewportContext* context{ _viewports.get(viewport) };
		if (context == nullptr)
		{
			return false;
		}
		const uint32_t width{ context->GetViewport().Width() };
		const uint32_t height{ context->GetViewport().Height() };
		// 描かれている絵と同じカメラ(確定済みの描画入力)を優先し、まだ無ければ現在のカメラ。
		const ViewportContext::CapturedView& captured{ context->GetCapturedView() };
		const CameraState* camera{ captured.hasCamera ? &captured.camera : context->Camera() };
		if (camera == nullptr || width == 0 || height == 0)
		{
			return false;
		}
		outView = TransformGizmo::MakeFrameView(BuildRenderView(*camera, width, height));
		return true;
	}

	Vector3f SplineEditSubsystem::HandleWorldPosition(const SplineComponent& spline, const WorldTransform& world,
		const uint32_t point, const HandleKind kind) const
	{
		// 接線の先端は確定済みの接線(Auto は計算値)から。表示と当たりと操作の起点を同じ値にする。
		const SplineCurve& curve{ spline.Curve() };
		const Vector3f position{ curve.PointPosition(point) };
		switch (kind)
		{
		case HandleKind::ArriveTangent:
			return ToWorldPoint(world, position - curve.ArriveTangent(point) * kTangentHandleScale);
		case HandleKind::LeaveTangent:
			return ToWorldPoint(world, position + curve.LeaveTangent(point) * kTangentHandleScale);
		case HandleKind::Point:
			break;
		}
		return ToWorldPoint(world, position);
	}

	bool SplineEditSubsystem::HandleClick(IViewportClient& client, const float x, const float y, const uint8_t modifiers)
	{
		GizmoFrameView view{};
		if (!MakeView(client.Viewport(), view))
		{
			_hasSelection = false;
			return false;
		}
		const float dpi{ TransformGizmo::Get().DpiScale() };
		const float pickRadius{ kPickPx * dpi };

		// 1) 選んでいる点の接線の先端(点より手前に描くので優先)。
		if (SplineComponent* selected{ ResolveSelected() })
		{
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _selection.entity }) };
			float best{ pickRadius * pickRadius };
			bool hit{ false };
			HandleKind hitKind{ HandleKind::Point };
			for (const HandleKind kind : { HandleKind::ArriveTangent, HandleKind::LeaveTangent })
			{
				float sx{ 0.0f };
				float sy{ 0.0f };
				if (TransformGizmo::ProjectToScreen(view,
					HandleWorldPosition(*selected, world, _selection.point, kind), sx, sy))
				{
					if (const float d{ DistanceSq2D(sx, sy, x, y) }; d <= best)
					{
						best = d;
						hit = true;
						hitKind = kind;
					}
				}
			}
			if (hit)
			{
				_selection.kind = hitKind;
				return true;
			}
		}

		// 2) 選択中スプラインの点(最寄り)。
		bool hitPoint{ false };
		float bestPoint{ pickRadius * pickRadius };
		Selection pointHit{};
		// 3) Ctrl: 曲線(最寄りの区間上のキー)。
		const bool insert{ (modifiers & 0x1) != 0 };
		bool hitCurve{ false };
		float bestCurve{ kCurvePickPx * dpi };
		uint64_t curveEntity{ 0 };
		SplineComponent* curveSpline{ nullptr };
		float curveKey{ 0.0f };

		ForEachSelectedSpline([&](const uint64_t entityRaw, SplineComponent& spline)
		{
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ entityRaw }) };
			const SplineCurve& curve{ spline.Curve() };
			for (uint32_t i{ 0 }; i < curve.NumPoints(); ++i)
			{
				float sx{ 0.0f };
				float sy{ 0.0f };
				if (!TransformGizmo::ProjectToScreen(view, ToWorldPoint(world, curve.PointPosition(i)), sx, sy))
				{
					continue;
				}
				if (const float d{ DistanceSq2D(sx, sy, x, y) }; d <= bestPoint)
				{
					bestPoint = d;
					hitPoint = true;
					pointHit = Selection{ entityRaw, spline.GetComponentHandle(), i, HandleKind::Point };
				}
			}
			if (!insert)
			{
				return;
			}
			// 曲線は弧長表と同じ分割の折れ線で当てる(見えている線と同じ)。
			constexpr uint32_t kSteps{ SplineCurve::kSamplesPerSegment };
			const uint32_t segments{ curve.NumSegments() };
			float prevX{ 0.0f };
			float prevY{ 0.0f };
			bool prevValid{ TransformGizmo::ProjectToScreen(view, ToWorldPoint(world, curve.Position(0.0f)), prevX, prevY) };
			for (uint32_t step{ 1 }; step <= segments * kSteps; ++step)
			{
				const float key{ static_cast<float>(step) / static_cast<float>(kSteps) };
				float sx{ 0.0f };
				float sy{ 0.0f };
				const bool valid{ TransformGizmo::ProjectToScreen(view, ToWorldPoint(world, curve.Position(key)), sx, sy) };
				if (valid && prevValid)
				{
					float t{ 0.0f };
					if (const float d{ DistancePointSegment2D(x, y, prevX, prevY, sx, sy, t) }; d <= bestCurve)
					{
						bestCurve = d;
						hitCurve = true;
						curveEntity = entityRaw;
						curveSpline = &spline;
						curveKey = key - (1.0f - t) / static_cast<float>(kSteps);
					}
				}
				prevX = sx;
				prevY = sy;
				prevValid = valid;
			}
		});

		if (hitPoint)
		{
			_selection = pointHit;
			_hasSelection = true;
			return true;
		}
		if (insert && hitCurve && curveSpline != nullptr)
		{
			// 当たった区間の後ろへ Auto の点を足す(形は前後の点の Catmull-Rom で自然につながる)。
			const uint32_t segment{ static_cast<uint32_t>(std::floor(curveKey)) };
			SplinePoint point{};
			point.position = curveSpline->Curve().Position(curveKey);
			point.type = SplinePointType::Auto;
			Send(*curveSpline, static_cast<uint8_t>(GizmoTransformPhase::Begin));
			curveSpline->InsertPoint(segment + 1, point);
			Send(*curveSpline, static_cast<uint8_t>(GizmoTransformPhase::Commit));
			_selection = Selection{ curveEntity, curveSpline->GetComponentHandle(), segment + 1, HandleKind::Point };
			_hasSelection = true;
			ZEN_LOG(LogSplineEdit, Info, u8"[Spline] 点を追加しました(index {Index})", segment + 1);
			return true;
		}

		_hasSelection = false; // 外れた = ハンドルの選択を解いて通常のピックへ
		return false;
	}

	bool SplineEditSubsystem::DeleteSelectedPoint()
	{
		SplineComponent* spline{ ResolveSelected() };
		if (spline == nullptr || _selection.kind != HandleKind::Point)
		{
			return false;
		}
		// 点を選んでいる間の Delete はエンティティへ流さない(消せなくても「点を消すつもり」で押されている)。
		if (spline->NumPoints() <= kMinPoints)
		{
			ZEN_LOG(LogSplineEdit, Warning, u8"[Spline] 点が {Min} 個以下のため消せません", kMinPoints);
			return true;
		}
		Send(*spline, static_cast<uint8_t>(GizmoTransformPhase::Begin));
		spline->RemovePoint(_selection.point);
		Send(*spline, static_cast<uint8_t>(GizmoTransformPhase::Commit));
		if (_selection.point >= spline->NumPoints())
		{
			_selection.point = spline->NumPoints() - 1;
		}
		return true;
	}

	//------------------------------------------------------------------
	// ギズモ
	//------------------------------------------------------------------

	void SplineEditSubsystem::FollowGizmo(TransformGizmo& gizmo)
	{
		const SplineComponent* spline{ ResolveSelected() };
		if (spline == nullptr)
		{
			return;
		}
		// 軸 = エンティティの回転(ギズモの Local 空間 = スプラインのローカル軸)。スケールは常に 1 から始める。
		const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _selection.entity }) };
		_followPose.translation = HandleWorldPosition(*spline, world, _selection.point, _selection.kind);
		_followPose.rotation = world.rotation;
		_followPose.scale = Vector3f{ 1.0f, 1.0f, 1.0f };
		gizmo.SetPosition(_followPose.translation);
		gizmo.SetRotation(_followPose.rotation);
		gizmo.SetScale(_followPose.scale);
	}

	void SplineEditSubsystem::BeginGizmoDrag(const TransformGizmo& gizmo)
	{
		SplineComponent* spline{ ResolveSelected() };
		_dragging = spline != nullptr;
		if (!_dragging)
		{
			return;
		}
		const Span<const SplinePoint> points{ spline->Points() };
		_dragStartPoints.assign(points.begin(), points.end());
		const SplineCurve& curve{ spline->Curve() };
		_dragStartArrive = curve.ArriveTangent(_selection.point);
		_dragStartLeave = curve.LeaveTangent(_selection.point);
		_dragEntityWorld = ComputeWorldTransform(_world, EntityHandle{ _selection.entity });
		// 書き戻す**前**の値を送る(Undo の基準)。ギズモはもう 1 フレーム動いているが、点列はまだ触っていない。
		Send(*spline, static_cast<uint8_t>(GizmoTransformPhase::Begin));
		UpdateGizmoDrag(gizmo, /*sendLive*/ false);
	}

	void SplineEditSubsystem::UpdateGizmoDrag(const TransformGizmo& gizmo, const bool sendLive)
	{
		SplineComponent* spline{ _dragging ? ResolveSelected() : nullptr };
		if (spline == nullptr || _selection.point >= _dragStartPoints.size())
		{
			return;
		}
		std::vector<SplinePoint> points{ _dragStartPoints };
		SplinePoint& point{ points[_selection.point] };
		const WorldTransform& entity{ _dragEntityWorld };
		const Vector3f pointWorld{ ToWorldPoint(entity, point.position) };
		const Vector3f handleWorld{ gizmo.Position() };

		switch (_selection.kind)
		{
		case HandleKind::Point:
		{
			if (gizmo.Mode() == GizmoMode::Translate)
			{
				point.position = ToLocalPoint(entity, handleWorld);
				break;
			}
			// 回転/スケール = 接線を回す/伸ばす。開始姿勢(_followPose)の空間で表した接線に今の姿勢を掛ける。
			const Quaternion startInverse{ _followPose.rotation.Conjugated() };
			const auto transformTangent{ [&](const Vector3f& localTangent)
			{
				const Vector3f inGizmo{ startInverse.RotateVector(ToWorldVector(entity, localTangent)) };
				return ToLocalVector(entity, gizmo.Rotation().RotateVector(gizmo.Scale() * inGizmo));
			} };
			point.arriveTangent = transformTangent(_dragStartArrive);
			point.leaveTangent = transformTangent(_dragStartLeave);
			if (point.type != SplinePointType::CurveBreak)
			{
				point.type = SplinePointType::Curve; // Auto / Linear / Constant の接線を動かした = 手動の接線へ
			}
			break;
		}
		case HandleKind::ArriveTangent:
		case HandleKind::LeaveTangent:
		{
			// 先端 = 位置 ± 接線 / 3 なので、接線 = ±3 × (先端 - 位置)。
			const bool arrive{ _selection.kind == HandleKind::ArriveTangent };
			const Vector3f delta{ arrive ? (pointWorld - handleWorld) : (handleWorld - pointWorld) };
			const Vector3f tangent{ ToLocalVector(entity, delta / kTangentHandleScale) };
			if (point.type == SplinePointType::CurveBreak)
			{
				point.arriveTangent = arrive ? tangent : _dragStartArrive;
				point.leaveTangent = arrive ? _dragStartLeave : tangent;
			}
			else
			{
				point.type = SplinePointType::Curve; // 入と出がそろって動く
				point.arriveTangent = tangent;
				point.leaveTangent = tangent;
			}
			break;
		}
		}

		spline->SetPoints(Span<const SplinePoint>{ points.data(), points.size() });
		if (sendLive)
		{
			Send(*spline, static_cast<uint8_t>(GizmoTransformPhase::Live));
		}
	}

	void SplineEditSubsystem::CommitGizmoDrag()
	{
		if (!_dragging)
		{
			return;
		}
		_dragging = false;
		// 確定値 = 前フレームまでに書き戻した点列。選択が外れていても(ドラッグ中に消された等)個体があれば送る。
		if (SplineComponent* spline{ Cast<SplineComponent>(_selection.component.Resolve(_world)) })
		{
			Send(*spline, static_cast<uint8_t>(GizmoTransformPhase::Commit));
		}
		_dragStartPoints.clear();
	}

	void SplineEditSubsystem::Send(const SplineComponent& spline, const uint8_t phase) const
	{
		if (_link == nullptr || _sceneSync == nullptr)
		{
			return;
		}
		// エディタが持つ id はエディタ採番(entity / コンポーネントとも)。エディタ由来でない個体は書き戻し先が無い。
		const uint64_t entityId{ _sceneSync->ToEditorId(static_cast<uint64_t>(spline.GetOwner())) };
		const uint64_t componentId{ _sceneSync->ToEditorComponentId(spline.GetComponentHandle()) };
		if (entityId == 0 || componentId == 0)
		{
			return;
		}
		std::vector<SplinePointWire> wire{};
		wire.reserve(spline.NumPoints());
		for (const SplinePoint& point : spline.Points())
		{
			wire.push_back(ToWire(point));
		}
		_link->Send<SplinePointsChangedMsg>([&](ProductBlobBuilder<SplinePointsChangedMsg>& builder)
			{
				SplinePointsChangedMsg& root{ builder.Root() };
				root.entityId = entityId;
				root.componentId = componentId;
				root.phase = phase;
				root.points = builder.Append(Span<const SplinePointWire>{ wire.data(), wire.size() });
			});
	}

	//------------------------------------------------------------------
	// 毎フレーム
	//------------------------------------------------------------------

	void SplineEditSubsystem::Tick()
	{
		if (_hasSelection && !_dragging && ResolveSelected() == nullptr)
		{
			_hasSelection = false; // 選択 entity から外れた・個体や点が消えた
		}
		const ViewportId focused{ _viewportClients.Focus() };
		GizmoFrameView view{};
		bool hasView{ false };
		if (focused != ViewportId::invalid())
		{
			hasView = MakeView(focused, view);
		}
		if (!hasView)
		{
			for (IViewportClient* const client : _viewportClients.Clients())
			{
				if (client != nullptr && MakeView(client->Viewport(), view))
				{
					hasView = true;
					break;
				}
			}
		}
		DrawHandles(hasView ? &view : nullptr);
	}

	void SplineEditSubsystem::DrawHandles(const GizmoFrameView* view)
	{
		if (view == nullptr)
		{
			return;
		}
		// この World のシーンを映すビューにだけ出す + ショーフラグ「スプライン」で消せる分類。
		WorldRenderAttachment* render{ _world.Subsystems().Get<WorldRenderAttachment>() };
		const DebugDrawChannelScope channel{ render != nullptr ? reinterpret_cast<uint64_t>(&render->Scene()) : 0ull };
		const DebugDrawCategoryScope category{ DebugDrawCategory::SplineGizmo };

		const float dpi{ TransformGizmo::Get().DpiScale() };
		const SplineComponent* selected{ ResolveSelected() };
		const auto drawBox{ [&](const Vector3f& center, const float halfPx, const LinearColor& color)
		{
			const float half{ halfPx * dpi * TransformGizmo::WorldPerPixel(*view, center) };
			if (half > 0.0f)
			{
				// 深度テストなし = 地面やメッシュに埋まっても掴める。
				DebugDraw::Box(center, Vector3f{ half, half, half }, Quaternion::Identity, color, 0.0f, /*depthTest*/ false);
			}
		} };

		ForEachSelectedSpline([&](const uint64_t entityRaw, const SplineComponent& spline)
		{
			const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ entityRaw }) };
			const SplineCurve& curve{ spline.Curve() };
			const bool isSelectedSpline{ selected == &spline };
			for (uint32_t i{ 0 }; i < curve.NumPoints(); ++i)
			{
				const bool isSelectedPoint{ isSelectedSpline && i == _selection.point };
				const Vector3f position{ ToWorldPoint(world, curve.PointPosition(i)) };
				drawBox(position, isSelectedPoint ? kSelectedPointHalfPx : kPointHalfPx,
					isSelectedPoint && _selection.kind == HandleKind::Point ? kSelectedColor : kPointColor);
				if (!isSelectedPoint)
				{
					continue;
				}
				// 選んだ点だけ入/出の接線(先端 = ベジエの制御点)。
				for (const HandleKind kind : { HandleKind::ArriveTangent, HandleKind::LeaveTangent })
				{
					const Vector3f tip{ HandleWorldPosition(spline, world, i, kind) };
					const LinearColor color{ _selection.kind == kind ? kSelectedColor : kTangentColor };
					DebugDraw::Line(position, tip, color, 0.0f, /*depthTest*/ false);
					drawBox(tip, kTangentHalfPx, color);
				}
			}
		});
	}
}
