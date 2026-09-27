#include <ZnEditorRuntime/ComponentEditVisualizerSubsystem.h>

#include <ZnCore/Reflection/TypeInfo.h>
#include <ZnEditorRuntime/EditorLinkMessages.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(バージョンハッシュ)
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/EntityAssembly.h> // WriteNamedFieldDocument
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnPhysicsIntegration/WorldQueryAttachment.h> // 当たりの無いクリックのワールド位置(物理クエリ層)

#include <cmath>
#include <cstring>

namespace zen
{
	namespace
	{
		[[nodiscard]] float DistanceSq2D(const float ax, const float ay, const float bx, const float by)
		{
			const float dx{ ax - bx };
			const float dy{ ay - by };
			return dx * dx + dy * dy;
		}

		/** 画面上の点と線分の距離²(outT = 線分上の位置 0..1)。 */
		[[nodiscard]] float DistanceSqPointSegment2D(const float px, const float py, const float ax, const float ay,
			const float bx, const float by, float& outT)
		{
			const float abx{ bx - ax };
			const float aby{ by - ay };
			const float lengthSq{ abx * abx + aby * aby };
			float t{ lengthSq > 1.0e-8f ? ((px - ax) * abx + (py - ay) * aby) / lengthSq : 0.0f };
			t = t < 0.0f ? 0.0f : (t > 1.0f ? 1.0f : t);
			outT = t;
			return DistanceSq2D(px, py, ax + abx * t, ay + aby * t);
		}

		[[nodiscard]] Vector3f SafeRatio(const Vector3f& current, const Vector3f& previous)
		{
			const auto ratio{ [](const float c, const float p) { return (p > 1.0e-8f || p < -1.0e-8f) ? c / p : 1.0f; } };
			return Vector3f{ ratio(current.GetX(), previous.GetX()), ratio(current.GetY(), previous.GetY()),
				ratio(current.GetZ(), previous.GetZ()) };
		}
	}

	//------------------------------------------------------------------
	// 登録簿
	//------------------------------------------------------------------

	ComponentEditVisualizerRegistry& ComponentEditVisualizerRegistry::Get() noexcept
	{
		static ComponentEditVisualizerRegistry instance{};
		return instance;
	}

	void ComponentEditVisualizerRegistry::Register(std::unique_ptr<IComponentEditVisualizer> visualizer)
	{
		if (visualizer == nullptr)
		{
			return;
		}
		Unregister(visualizer->TargetType()); // 同じ型は後勝ち
		_visualizers.push_back(std::move(visualizer));
	}

	void ComponentEditVisualizerRegistry::Unregister(const TypeInfo& targetType)
	{
		for (auto it{ _visualizers.begin() }; it != _visualizers.end(); ++it)
		{
			if (&(*it)->TargetType() == &targetType)
			{
				_visualizers.erase(it);
				return;
			}
		}
	}

	bool ComponentEditVisualizerRegistry::Contains(const IComponentEditVisualizer* visualizer) const noexcept
	{
		for (const std::unique_ptr<IComponentEditVisualizer>& registered : _visualizers)
		{
			if (registered.get() == visualizer)
			{
				return true;
			}
		}
		return false;
	}

	IComponentEditVisualizer* ComponentEditVisualizerRegistry::Find(const TypeInfo& componentType) const
	{
		// 最も派生側(継承の深い)の登録を選ぶ = 基底と派生の両方が登録されていたら派生の方。
		IComponentEditVisualizer* best{ nullptr };
		for (const std::unique_ptr<IComponentEditVisualizer>& visualizer : _visualizers)
		{
			const TypeInfo& target{ visualizer->TargetType() };
			if (componentType.IsChildOf(target) && (best == nullptr || target.IsChildOf(best->TargetType())))
			{
				best = visualizer.get();
			}
		}
		return best;
	}

	//------------------------------------------------------------------
	// 枠組み
	//------------------------------------------------------------------

	ComponentEditVisualizerSubsystem::ComponentEditVisualizerSubsystem(EditorEngine& editor, World& world,
		ViewportContextRegistry& viewports, ViewportClientList& viewportClients, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _world{ world }
		, _viewports{ viewports }
		, _viewportClients{ viewportClients }
		, _tickScheduler{ tickScheduler }
	{
	}

	ComponentEditVisualizerSubsystem::~ComponentEditVisualizerSubsystem() = default;

	void ComponentEditVisualizerSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 書き戻しの送信先
		builder.Required<SceneSyncSubsystem>();  // 選択セット・id の越境変換・ギズモ対象の差し替え口
	}

	void ComponentEditVisualizerSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_sceneSync = &collection.GetRequired<SceneSyncSubsystem>();
		_sceneSync->SetGizmoTargetOverride(&_gizmoTarget);
		RegisterEngineComponentEditVisualizers();

		_tick.BindLambda([this](const TickInfo&) { Tick(); });
		_tick.SetGroup(TickGroup::PreRender);
		_tick.SetDebugName(u8"ComponentEditVisualizer.Draw");
		_tickScheduler.Register(_tick);
	}

	void ComponentEditVisualizerSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_tick);
		EndEditing();
		if (_sceneSync != nullptr)
		{
			_sceneSync->SetGizmoTargetOverride(nullptr);
		}
		_proxies.clear();
		_sceneSync = nullptr;
		_link = nullptr;
	}

	bool ComponentEditVisualizerSubsystem::IsEntitySelected(const uint64_t entityRaw) const
	{
		if (_sceneSync == nullptr || entityRaw == 0)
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

	EntityComponent* ComponentEditVisualizerSubsystem::ResolveEdited() const
	{
		if (_editedVisualizer == nullptr || !IsEntitySelected(_editedEntity))
		{
			return nullptr;
		}
		EntityComponent* component{ _editedComponent.Resolve(_world) };
		// プラグインの ShutdownModule で登録が外れた visualizer は、指しているだけで触らない。
		if (component == nullptr || ComponentEditVisualizerRegistry::Get().Find(component->GetTypeInfo()) != _editedVisualizer)
		{
			return nullptr;
		}
		return component;
	}

	void ComponentEditVisualizerSubsystem::SetEdited(const uint64_t entity, const ComponentHandle component,
		IComponentEditVisualizer* visualizer)
	{
		if (_editedVisualizer != nullptr && (_editedVisualizer != visualizer || !(_editedComponent == component)))
		{
			EndEditing(); // 別の個体へ移る = 前の visualizer のサブ選択を捨てさせる
		}
		_editedEntity = entity;
		_editedComponent = component;
		_editedVisualizer = visualizer;
	}

	void ComponentEditVisualizerSubsystem::EndEditing()
	{
		IComponentEditVisualizer* const visualizer{ _editedVisualizer };
		_editedVisualizer = nullptr;
		_editedEntity = 0;
		_editedComponent = ComponentHandle{};
		// 登録が外れた後(プラグインの unload)の visualizer は呼ばない(もう破棄されている)。
		if (visualizer != nullptr && ComponentEditVisualizerRegistry::Get().Contains(visualizer))
		{
			visualizer->EndEditing();
		}
	}

	bool ComponentEditVisualizerSubsystem::MakeView(const ViewportId viewport, GizmoFrameView& outView) const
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

	//------------------------------------------------------------------
	// 毎フレーム: 検証 + 描画 + 当たりの収集
	//------------------------------------------------------------------

	void ComponentEditVisualizerSubsystem::Tick()
	{
		if (_editedVisualizer != nullptr && !_dragging && ResolveEdited() == nullptr)
		{
			EndEditing(); // 選択から外れた・個体が消えた・登録が外れた
		}
		_proxies.clear();
		if (_sceneSync == nullptr)
		{
			return;
		}

		// 描画の基準 = フォーカス中のペイン(画面一定サイズの換算)。当たりはワールドで持つのでどのペインでも効く。
		GizmoFrameView view{};
		bool hasView{ false };
		if (const ViewportId focused{ _viewportClients.Focus() }; focused != ViewportId::invalid())
		{
			hasView = MakeView(focused, view);
		}
		for (IViewportClient* const client : _viewportClients.Clients())
		{
			if (hasView)
			{
				break;
			}
			hasView = client != nullptr && MakeView(client->Viewport(), view);
		}
		if (!hasView)
		{
			return;
		}

		// この World のシーンを映すビューにだけ出す(プレビュー等へ漏らさない)。
		WorldRenderAttachment* render{ _world.Subsystems().Get<WorldRenderAttachment>() };
		const DebugDrawChannelScope channel{ render != nullptr ? reinterpret_cast<uint64_t>(&render->Scene()) : 0ull };
		const float dpi{ TransformGizmo::Get().DpiScale() };
		const ComponentEditVisualizerRegistry& registry{ ComponentEditVisualizerRegistry::Get() };
		const EntityComponent* edited{ ResolveEdited() };

		for (const uint64_t raw : _sceneSync->SelectedEntities())
		{
			Entity* entity{ raw != 0 ? _world.GetEntity(EntityHandle{ raw }) : nullptr };
			if (entity == nullptr)
			{
				continue;
			}
			bool worldComputed{ false };
			WorldTransform world{};
			entity->ForEachComponent([&](EntityComponent& component)
			{
				IComponentEditVisualizer* visualizer{ registry.Find(component.GetTypeInfo()) };
				if (visualizer == nullptr)
				{
					return;
				}
				if (!worldComputed)
				{
					world = ComputeWorldTransform(_world, EntityHandle{ raw });
					worldComputed = true;
				}
				std::vector<ComponentVisualizerHitProxy> proxies{};
				ComponentVisualizerDrawContext context{ view, dpi, proxies, _world };
				{
					const DebugDrawCategoryScope category{ visualizer->Category() };
					visualizer->Draw(component, world, &component == edited, context);
				}
				for (const ComponentVisualizerHitProxy& proxy : proxies)
				{
					_proxies.push_back(CollectedProxy{ proxy, raw, component.GetComponentHandle(), visualizer });
				}
			});
		}
	}

	//------------------------------------------------------------------
	// 入力
	//------------------------------------------------------------------

	bool ComponentEditVisualizerSubsystem::HandleClick(IViewportClient& client, const float x, const float y,
		const uint8_t modifiers)
	{
		GizmoFrameView view{};
		if (_proxies.empty() || !MakeView(client.Viewport(), view))
		{
			EndEditing();
			return false;
		}
		const float dpi{ TransformGizmo::Get().DpiScale() };

		// 最寄りの当たり。点は線分より優先する(点の上で線分にも当たるのが普通なので、同じ距離なら点)。
		const CollectedProxy* best{ nullptr };
		float bestDistanceSq{ 0.0f };
		float bestT{ 0.0f };
		bool bestIsPoint{ false };
		for (const CollectedProxy& collected : _proxies)
		{
			const ComponentVisualizerHitProxy& proxy{ collected.proxy };
			const float radius{ proxy.radiusPx * dpi };
			float ax{ 0.0f };
			float ay{ 0.0f };
			if (!TransformGizmo::ProjectToScreen(view, proxy.a, ax, ay))
			{
				continue;
			}
			float distanceSq{ 0.0f };
			float t{ 0.0f };
			const bool isPoint{ proxy.shape == ComponentVisualizerHitProxy::Shape::Point };
			if (isPoint)
			{
				distanceSq = DistanceSq2D(x, y, ax, ay);
			}
			else
			{
				float bx{ 0.0f };
				float by{ 0.0f };
				if (!TransformGizmo::ProjectToScreen(view, proxy.b, bx, by))
				{
					continue;
				}
				distanceSq = DistanceSqPointSegment2D(x, y, ax, ay, bx, by, t);
			}
			if (distanceSq > radius * radius)
			{
				continue;
			}
			const bool better{ best == nullptr || (isPoint && !bestIsPoint)
				|| (isPoint == bestIsPoint && distanceSq < bestDistanceSq) };
			if (better)
			{
				best = &collected;
				bestDistanceSq = distanceSq;
				bestT = t;
				bestIsPoint = isPoint;
			}
		}

		if (best == nullptr)
		{
			// 当たり無し。編集中の個体があって Ctrl なら「その場所へ」(HandleWorldClick = スプラインの点をクリックで足す等)。
			return HandleWorldClick(view, x, y, modifiers);
		}

		EntityComponent* component{ best->component.Resolve(_world) };
		if (component == nullptr)
		{
			EndEditing();
			return false;
		}
		const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ best->entity }) };
		ComponentVisualizerClick click{};
		click.proxyId = best->proxy.id;
		click.segmentT = bestT;
		click.worldPosition = bestIsPoint ? best->proxy.a : Vector3f::Lerp(best->proxy.a, best->proxy.b, bestT);
		click.ctrl = (modifiers & 0x1) != 0;
		click.shift = (modifiers & 0x2) != 0;

		// 値を変える操作(点の追加等)に備えて、変える前の値を控えておく(Begin で送る)。
		IComponentEditVisualizer* const visualizer{ best->visualizer };
		const uint64_t entity{ best->entity };
		const ComponentHandle handle{ best->component };
		const std::vector<std::byte> before{ WriteNamedFieldDocument(*component, component->GetTypeInfo()) };
		SetEdited(entity, handle, visualizer); // HandleClick の前に: 前の個体の EndEditing が新しいサブ選択を消さないように
		const ComponentVisualizerReply reply{ visualizer->HandleClick(*component, world, click) };
		switch (reply)
		{
		case ComponentVisualizerReply::Unhandled:
			EndEditing();
			return false;
		case ComponentVisualizerReply::Modified:
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Begin), &before);
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Commit));
			return true;
		case ComponentVisualizerReply::Handled:
			return true;
		}
		return true;
	}

	bool ComponentEditVisualizerSubsystem::HandleWorldClick(const GizmoFrameView& view, const float x, const float y, const uint8_t modifiers)
	{
		const bool ctrl{ (modifiers & 0x1) != 0 };
		EntityComponent* component{ ctrl ? ResolveEdited() : nullptr };
		if (component == nullptr || _dragging)
		{
			EndEditing(); // 外れた = 編集を終えて通常のピックへ
			return false;
		}
		ComponentVisualizerWorldClick click{};
		click.ctrl = ctrl;
		click.shift = (modifiers & 0x2) != 0;
		// カーソルのワールドレイ(TAA ジッタ前の viewProj。TerrainBrushSubsystem と同形)。
		{
			const float ndcX{ (x / (std::max)(view.viewportWidth, 1.0f)) * 2.0f - 1.0f };
			const float ndcY{ 1.0f - (y / (std::max)(view.viewportHeight, 1.0f)) * 2.0f };
			float m[16];
			std::memcpy(m, &view.invViewProj, sizeof(m));
			const float hx{ m[0] * ndcX + m[4] * ndcY + m[8] + m[12] };
			const float hy{ m[1] * ndcX + m[5] * ndcY + m[9] + m[13] };
			const float hz{ m[2] * ndcX + m[6] * ndcY + m[10] + m[14] };
			const float hw{ m[3] * ndcX + m[7] * ndcY + m[11] + m[15] };
			const float invW{ (std::abs(hw) > 1.0e-12f) ? (1.0f / hw) : 0.0f };
			const Vector3f nearWorld{ hx * invW, hy * invW, hz * invW };
			if (view.orthographic)
			{
				const Vector3f offset{ nearWorld - view.cameraPos };
				click.rayOrigin = view.cameraPos + offset - view.cameraForward * Vector3f::Dot(offset, view.cameraForward);
				click.rayDirection = view.cameraForward;
			}
			else
			{
				click.rayOrigin = view.cameraPos;
				const Vector3f dir{ nearWorld - view.cameraPos };
				const float length{ dir.Length() };
				click.rayDirection = length > 1.0e-8f ? dir * (1.0f / length) : view.cameraForward;
			}
		}
		// 物理クエリ層(表示中の形状 + 地形)へ落とす。無ければ当たり無しのまま visualizer に渡す(レイだけで決める実装もあり得る)。
		if (WorldQueryAttachment* query{ _world.Subsystems().Get<WorldQueryAttachment>() })
		{
			query->Refresh();
			PhysicsQueryFilter filter{};
			filter.layerMask = WorldQueryAttachment::kLayerVisible;
			PhysicsQueryHit hit{};
			constexpr float kMaxDistance{ 100000.0f };
			if (query->CastRay(click.rayOrigin, click.rayDirection, kMaxDistance, filter, hit))
			{
				click.hasHit = true;
				click.hitPosition = hit.position;
				click.hitNormal = hit.normal;
			}
		}
		const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _editedEntity }) };
		const std::vector<std::byte> before{ WriteNamedFieldDocument(*component, component->GetTypeInfo()) };
		const ComponentVisualizerReply reply{ _editedVisualizer->HandleWorldClick(*component, world, click) };
		switch (reply)
		{
		case ComponentVisualizerReply::Unhandled:
			EndEditing();
			return false;
		case ComponentVisualizerReply::Modified:
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Begin), &before);
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Commit));
			return true;
		case ComponentVisualizerReply::Handled:
			return true;
		}
		return true;
	}

	bool ComponentEditVisualizerSubsystem::HandleKey(const Key key)
	{
		EntityComponent* component{ ResolveEdited() };
		if (component == nullptr || _dragging)
		{
			return false;
		}
		const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _editedEntity }) };
		const std::vector<std::byte> before{ WriteNamedFieldDocument(*component, component->GetTypeInfo()) };
		const ComponentVisualizerReply reply{ _editedVisualizer->HandleKey(*component, world, key) };
		if (reply == ComponentVisualizerReply::Modified)
		{
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Begin), &before);
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Commit));
		}
		return reply != ComponentVisualizerReply::Unhandled;
	}

	//------------------------------------------------------------------
	// ギズモ
	//------------------------------------------------------------------

	bool ComponentEditVisualizerSubsystem::OwnsGizmo() const
	{
		const EntityComponent* component{ ResolveEdited() };
		if (component == nullptr)
		{
			return false;
		}
		WorldTransform widget{};
		return _editedVisualizer->GetWidgetTransform(
			*component, ComputeWorldTransform(_world, EntityHandle{ _editedEntity }), widget);
	}

	void ComponentEditVisualizerSubsystem::FollowGizmo(TransformGizmo& gizmo)
	{
		const EntityComponent* component{ ResolveEdited() };
		if (component == nullptr)
		{
			return;
		}
		WorldTransform widget{};
		if (!_editedVisualizer->GetWidgetTransform(
			*component, ComputeWorldTransform(_world, EntityHandle{ _editedEntity }), widget))
		{
			return;
		}
		widget.scale = Vector3f{ 1.0f, 1.0f, 1.0f }; // スケールの差分は 1 からの倍率で渡す
		gizmo.SetPosition(widget.translation);
		gizmo.SetRotation(widget.rotation);
		gizmo.SetScale(widget.scale);
		_previousWidget = widget;
	}

	void ComponentEditVisualizerSubsystem::BeginGizmoDrag(const TransformGizmo& gizmo)
	{
		EntityComponent* component{ ResolveEdited() };
		_dragging = component != nullptr;
		_dragBeganSent = false;
		_dragStartFields.clear();
		if (!_dragging)
		{
			return;
		}
		// Begin は最初に値が変わったときに送る(動かさずに離したら何も送らない)。基準は**書き戻す前**の値。
		_dragStartFields = WriteNamedFieldDocument(*component, component->GetTypeInfo());
		// ギズモはもう 1 フレーム動いている(_previousWidget は FollowGizmo で合わせた開始姿勢)。
		UpdateGizmoDrag(gizmo, /*sendLive*/ false);
	}

	void ComponentEditVisualizerSubsystem::UpdateGizmoDrag(const TransformGizmo& gizmo, const bool sendLive)
	{
		EntityComponent* component{ _dragging ? ResolveEdited() : nullptr };
		if (component == nullptr)
		{
			return;
		}
		ComponentVisualizerDelta delta{};
		delta.mode = gizmo.Mode();
		delta.translation = gizmo.Position() - _previousWidget.translation;
		delta.rotation = gizmo.Rotation() * _previousWidget.rotation.Conjugated();
		delta.scale = SafeRatio(gizmo.Scale(), _previousWidget.scale);
		_previousWidget = WorldTransform{ gizmo.Position(), gizmo.Rotation(), gizmo.Scale() };

		const WorldTransform world{ ComputeWorldTransform(_world, EntityHandle{ _editedEntity }) };
		if (!_editedVisualizer->HandleInputDelta(*component, world, delta))
		{
			return;
		}
		if (!_dragBeganSent)
		{
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Begin), &_dragStartFields);
			_dragBeganSent = true;
		}
		if (sendLive)
		{
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Live));
		}
	}

	void ComponentEditVisualizerSubsystem::CommitGizmoDrag()
	{
		const bool began{ _dragBeganSent };
		_dragging = false;
		_dragBeganSent = false;
		_dragStartFields.clear();
		if (!began)
		{
			return; // 値を変えていない = 送るものが無い
		}
		// 確定値 = 前フレームまでに書いた値。選択が外れていても(ドラッグ中に選択が変わった等)個体があれば送る。
		if (const EntityComponent* component{ _editedComponent.Resolve(_world) })
		{
			Send(*component, static_cast<uint8_t>(GizmoTransformPhase::Commit));
		}
	}

	//------------------------------------------------------------------
	// 書き戻し
	//------------------------------------------------------------------

	void ComponentEditVisualizerSubsystem::Send(const EntityComponent& component, const uint8_t phase,
		const std::vector<std::byte>* fields) const
	{
		if (_link == nullptr || _sceneSync == nullptr)
		{
			return;
		}
		// エディタが持つ id はエディタ採番(entity / コンポーネントとも)。エディタ由来でない個体は書き戻し先が無い。
		const uint64_t entityId{ _sceneSync->ToEditorId(static_cast<uint64_t>(component.GetOwner())) };
		const uint64_t componentId{ _sceneSync->ToEditorComponentId(component.GetComponentHandle()) };
		if (entityId == 0 || componentId == 0)
		{
			return;
		}
		const std::vector<std::byte> current{ fields == nullptr
			? WriteNamedFieldDocument(component, component.GetTypeInfo()) : std::vector<std::byte>{} };
		const std::vector<std::byte>& document{ fields == nullptr ? current : *fields };
		_link->Send<ComponentFieldsChangedMsg>([&](ProductBlobBuilder<ComponentFieldsChangedMsg>& builder)
			{
				ComponentFieldsChangedMsg& root{ builder.Root() };
				root.entityId = entityId;
				root.componentId = componentId;
				root.phase = phase;
				root.fields = builder.Append(Span<const uint8_t>{
					reinterpret_cast<const uint8_t*>(document.data()), document.size() });
			});
	}
}
