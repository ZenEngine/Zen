#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include "SceneSyncWorldApplier.h"

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEngine/Assets/ResStaticMesh.h>
#include <ZnEngine/Components/StaticMeshComponent.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldTransform.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

#include <cmath>
#include <cstring>
#include <vector>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogSceneSync, Info, All);
	}

	SceneSyncSubsystem::SceneSyncSubsystem(EditorEngine& editor, World& world, ResourceManager& resources,
		RenderSceneBinder& renderBinding, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _world{ world }
		, _resources{ resources }
		, _renderBinding{ renderBinding }
		, _tickScheduler{ tickScheduler }
	{
	}

	SceneSyncSubsystem::~SceneSyncSubsystem() = default;

	void SceneSyncSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 受信ポンプの供給元
	}

	void SceneSyncSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_applier = std::make_unique<SceneSyncWorldApplier>(_world, _resources, _renderBinding);

		_pumpTick.BindLambda([this](const TickInfo&) { PumpMessages(); });
		_pumpTick.SetGroup(TickGroup::FrameBegin);
		_pumpTick.SetDebugName(u8"SceneSync.Pump");
		_tickScheduler.Register(_pumpTick);

		_gizmoFollowTick.BindLambda([this](const TickInfo&) { FollowSelection(); });
		_gizmoFollowTick.SetGroup(TickGroup::PreRender);
		_gizmoFollowTick.SetDebugName(u8"SceneSync.GizmoFollow");
		_tickScheduler.Register(_gizmoFollowTick);

		_gizmoWriteBackTick.BindLambda([this](const TickInfo& tick) { WriteBackGizmoDrag(tick.deltaSeconds); });
		_gizmoWriteBackTick.SetGroup(TickGroup::PostRender);
		_gizmoWriteBackTick.SetDebugName(u8"SceneSync.GizmoWriteBack");
		_tickScheduler.Register(_gizmoWriteBackTick);
	}

	void SceneSyncSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_gizmoWriteBackTick);
		_tickScheduler.Unregister(_gizmoFollowTick);
		_tickScheduler.Unregister(_pumpTick);
		_applier.reset();
		_link = nullptr;
	}

	uint64_t SceneSyncSubsystem::ToEditorId(uint64_t nativeRaw) const
	{
		return _applier != nullptr ? _applier->ToEditorId(nativeRaw) : 0;
	}

	void SceneSyncSubsystem::SetMeshPreviewHandlers(
		std::function<void(uint64_t sessionId, uint64_t requestId, const Guid& meshGuid)> onOpen,
		std::function<void(uint64_t sessionId)> onClose)
	{
		_onOpenMeshPreview = std::move(onOpen);
		_onCloseMeshPreview = std::move(onClose);
	}

	bool SceneSyncSubsystem::ComputeSelectionBounds(Vector3f& outCenter, float& outRadius) const
	{
		bool any{ false };
		Vector3f mn{ 0.0f, 0.0f, 0.0f };
		Vector3f mx{ 0.0f, 0.0f, 0.0f };
		// min/max は Windows マクロと衝突する(このユニットに windows.h が波及)ため std:: を使わず素の比較で行う。
		const auto minf{ [](float a, float b) { return a < b ? a : b; } };
		const auto maxf{ [](float a, float b) { return a > b ? a : b; } };
		const auto include{ [&](const Vector3f& p)
			{
				if (!any)
				{
					mn = p;
					mx = p;
					any = true;
					return;
				}
				mn = Vector3f{ minf(mn.GetX(), p.GetX()), minf(mn.GetY(), p.GetY()), minf(mn.GetZ(), p.GetZ()) };
				mx = Vector3f{ maxf(mx.GetX(), p.GetX()), maxf(mx.GetY(), p.GetY()), maxf(mx.GetZ(), p.GetZ()) };
			} };

		for (const uint64_t raw : _selectedNatives)
		{
			if (raw == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityId{ raw }) };
			if (entity == nullptr)
			{
				continue;
			}
			const WorldTransform xf{ ComputeWorldTransform(_world, EntityId{ raw }) };

			StaticMeshComponent* meshComponent{ entity->FindComponentByType<StaticMeshComponent>() };
			const ResStaticMesh* mesh{ (meshComponent != nullptr && meshComponent->Mesh()) ? meshComponent->Mesh().Get() : nullptr };
			if (mesh != nullptr)
			{
				// ローカル AABB の 8 隅をワールドへ変換して合成(WorldTransform の点変換規則: t + R*(S⊙p))。
				const Vector3f lo{ mesh->BoundsMin() };
				const Vector3f hi{ mesh->BoundsMax() };
				for (int corner{ 0 }; corner < 8; ++corner)
				{
					const Vector3f local{
						(corner & 1) ? hi.GetX() : lo.GetX(),
						(corner & 2) ? hi.GetY() : lo.GetY(),
						(corner & 4) ? hi.GetZ() : lo.GetZ() };
					const Vector3f scaled{
						local.GetX() * xf.scale.GetX(), local.GetY() * xf.scale.GetY(), local.GetZ() * xf.scale.GetZ() };
					include(xf.translation + xf.rotation.RotateVector(scaled));
				}
			}
			else
			{
				include(xf.translation); // メッシュ未解決/非メッシュ entity は位置だけ含める
			}
		}

		if (!any)
		{
			return false;
		}
		outCenter = (mn + mx) * 0.5f;
		const Vector3f extent{ (mx - mn) * 0.5f };
		outRadius = std::sqrt(
			extent.GetX() * extent.GetX() + extent.GetY() * extent.GetY() + extent.GetZ() * extent.GetZ());
		return true;
	}

	void SceneSyncSubsystem::PumpMessages()
	{
		EditorRuntimeMessage message{};
		while (_link->TryDequeue(message))
		{
			if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::SceneSync))
			{
				_applier->Apply(Span<const std::byte>{ message.payload.data(), message.payload.size() });
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::ConsoleCommand))
			{
				// エディタ(Output Log の入力欄)からのコンソールコマンド。結果はログ転送で
				// エディタ側へ戻る(SendLog 経由)。実行はゲームスレッド=ここで安全。
				const StringView commandLine{
					reinterpret_cast<const char8_t*>(message.payload.data()), message.payload.size() };
				const String result{ ConsoleRegistry::Get().Execute(commandLine) };
				ZEN_LOG(LogSceneSync, Info, u8"[Console] {Result}", result.GetData());
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::OpenMeshPreview))
			{
				// [u64 sessionId][u64 requestId][u64 guidLow][u64 guidHigh](LE)。
				if (_onOpenMeshPreview && message.payload.size() >= 32)
				{
					uint64_t values[4]{};
					std::memcpy(values, message.payload.data(), 32);
					_onOpenMeshPreview(values[0], values[1], Guid{ values[2], values[3] });
				}
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::CloseMeshPreview))
			{
				// [u64 sessionId](LE)。
				if (_onCloseMeshPreview && message.payload.size() >= 8)
				{
					uint64_t sessionId{ 0 };
					std::memcpy(&sessionId, message.payload.data(), 8);
					_onCloseMeshPreview(sessionId);
				}
			}
			else if (message.type == static_cast<int32_t>(EditorRuntimeMessageType::SetSelection))
			{
				// エディタの選択セット([i32 count][u64 entityId]…)。選択アウトラインの表示対象を差し替える。
				const std::byte* data{ message.payload.data() };
				const size_t size{ message.payload.size() };
				if (size >= 4)
				{
					int32_t count{ 0 };
					std::memcpy(&count, data, 4);
					const size_t expected{ 4 + static_cast<size_t>(count > 0 ? count : 0) * 8 };
					if (count >= 0 && size >= expected)
					{
						std::vector<uint64_t> entityRaws{};
						entityRaws.resize(static_cast<size_t>(count));
						if (count > 0)
						{
							std::memcpy(entityRaws.data(), data + 4, static_cast<size_t>(count) * 8);
						}
						// wire はエディタ採番 id。World/binder はネイティブ EntityId なので越境変換する
						// (未知 id = 0 は SetSelectedEntities 側で自然にスキップされる)。
						for (uint64_t& raw : entityRaws)
						{
							raw = _applier->ToNativeRaw(raw);
						}
						_renderBinding.SetSelectedEntities(
							Span<const uint64_t>{ entityRaws.data(), entityRaws.size() });
						// コンポーネント可視化(viz.Mode=選択中のみ)の選択セットも同じ場所で差し替える。
						WorldDebugVisualizer::Get().SetSelectedEntities(
							Span<const uint64_t>{ entityRaws.data(), entityRaws.size() });
						ZEN_LOG(LogSceneSync, Info, u8"[Selection] エディタから選択セットを受信: {Count} 件", count);
						_selectedNatives = std::move(entityRaws); // 複数選択ドラッグの対象セット

						// ギズモ連動: 末尾(=最後に選択された)から Transform を持つ entity をアンカーにする。
						_gizmoTargetNative = 0;
						for (auto it = _selectedNatives.rbegin(); it != _selectedNatives.rend(); ++it)
						{
							if (*it == 0)
							{
								continue;
							}
							Entity* entity{ _world.GetEntity(EntityId{ *it }) };
							TransformComponent* transform{
								entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
							if (transform != nullptr)
							{
								_gizmoTargetNative = *it;
								// ギズモは**ワールド空間**で表示する(子エンティティは親の transform が乗る)。
								const WorldTransform world{ ComputeWorldTransform(_world, EntityId{ *it }) };
								TransformGizmo::Get().SetPosition(world.translation);
								TransformGizmo::Get().SetRotation(world.rotation);
								TransformGizmo::Get().SetScale(world.scale);
								break;
							}
						}
						TransformGizmo::Get().SetVisible(_gizmoTargetNative != 0);
					}
				}
			}
		}
	}

	void SceneSyncSubsystem::FollowSelection()
	{
		// ギズモ⇔選択エンティティの連動(描画=ギズモ Update の前): 非ドラッグ中はエンティティへ追従
		// (エディタ側の transform 編集にも追随)。対象が消えていたら隠す。
		if (_gizmoTargetNative == 0)
		{
			return;
		}
		Entity* entity{ _world.GetEntity(EntityId{ _gizmoTargetNative }) };
		TransformComponent* transform{
			entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
		if (transform == nullptr)
		{
			_gizmoTargetNative = 0;
			TransformGizmo::Get().SetVisible(false); // 選択対象が破棄された
		}
		else if (!TransformGizmo::Get().IsDragging())
		{
			// ワールド空間で追従(子エンティティは親の transform 合成込み)。
			const WorldTransform world{ ComputeWorldTransform(_world, EntityId{ _gizmoTargetNative }) };
			TransformGizmo::Get().SetPosition(world.translation);
			TransformGizmo::Get().SetRotation(world.rotation);
			TransformGizmo::Get().SetScale(world.scale);
		}
	}

	void SceneSyncSubsystem::WriteBackGizmoDrag(const float deltaSeconds)
	{
		// ギズモのドラッグ書き戻し(描画=ギズモ Update の後): ギズモ姿勢を**選択セット全員**へ反映して
		// 描画側(メッシュ/アウトライン)を追従させ、**エディタへも書き戻す**(TransformChanged フレーム)。
		// 複数選択は「ドラッグ開始時のギズモ空間相対」を保持し、毎フレーム現在のギズモ姿勢へ合成する
		// (回転/スケールはアンカー=ギズモ位置をピボットに群全体が回る/伸びる)。
		//
		// ギズモにはドラッグ開始/終了の通知が無いので、前フレームとの比較でエッジを見る:
		//   立ち上がり = Begin(ドラッグ**前**の値。Undo の基準)/ ドラッグ中 = Live(間引き)/ 立ち下がり = Commit。
		const bool dragging{ _gizmoTargetNative != 0 && TransformGizmo::Get().IsDragging() };
		const bool wasDragging{ _wasGizmoDragging };
		_wasGizmoDragging = dragging;

		if (wasDragging && !dragging)
		{
			CommitGizmoDrag();
			return;
		}
		if (!dragging)
		{
			return;
		}
		if (!wasDragging)
		{
			BeginGizmoDrag();
			_liveSendAccumulator = 0.0f;
		}

		// ドラッグ中のライブ反映は間引く(毎フレーム送るとエディタ側の詳細パネル再構築が重い)。
		constexpr float kLiveSendInterval{ 1.0f / 30.0f };
		_liveSendAccumulator += deltaSeconds;
		const bool sendLive{ _liveSendAccumulator >= kLiveSendInterval };
		if (sendLive)
		{
			_liveSendAccumulator = 0.0f;
		}

		// ギズモは**ワールド空間**。各対象は「現在のギズモ姿勢 × 開始時の相対」でワールドを求め、
		// 親のワールド TRS で逆合成してローカルへ書き戻す(アンカーは相対=identity で従来と同じ)。
		const WorldTransform gizmoWorld{
			TransformGizmo::Get().Position(), TransformGizmo::Get().Rotation(), TransformGizmo::Get().Scale() };
		for (const GizmoDragEntry& entry : _dragEntries)
		{
			Entity* entity{ _world.GetEntity(EntityId{ entry.native }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr)
			{
				continue; // ドラッグ中に破棄された対象はスキップ
			}
			const WorldTransform world{ CombineTransforms(gizmoWorld, entry.relativeToGizmo) };
			const WorldTransform parentWorld{ ComputeWorldTransform(_world, entity->GetParent()) };
			const WorldTransform local{ ToLocalTransform(parentWorld, world) };
			transform->SetLocalTransform(local.translation, local.rotation, local.scale);
			_renderBinding.SyncEntity(*entity, EntityId{ entry.native });
			if (sendLive)
			{
				SendGizmoTransform(entry.native, *transform, GizmoTransformPhase::Live);
			}
		}
	}

	void SceneSyncSubsystem::BeginGizmoDrag()
	{
		_dragEntries.clear();
		Entity* target{ _world.GetEntity(EntityId{ _gizmoTargetNative }) };
		if (target == nullptr)
		{
			return;
		}
		// ギズモの開始姿勢 = アンカーのワールド TRS(まだ書き戻していないので FollowSelection と一致)。
		const WorldTransform gizmoStart{ ComputeWorldTransform(_world, EntityId{ _gizmoTargetNative }) };

		// 選択済み祖先を持つ entity は除外する(親が動けば子はワールドで追従する=二重適用の防止)。
		const auto hasSelectedAncestor{ [this](const Entity* entity)
			{
				for (EntityId parent{ entity->GetParent() }; !(parent == EntityId{});)
				{
					const uint64_t parentRaw{ static_cast<uint64_t>(parent) };
					for (const uint64_t selected : _selectedNatives)
					{
						if (selected == parentRaw)
						{
							return true;
						}
					}
					const Entity* parentEntity{ _world.GetEntity(parent) };
					if (parentEntity == nullptr)
					{
						break;
					}
					parent = parentEntity->GetParent();
				}
				return false;
			} };

		for (const uint64_t raw : _selectedNatives)
		{
			if (raw == 0)
			{
				continue;
			}
			Entity* entity{ _world.GetEntity(EntityId{ raw }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform == nullptr || hasSelectedAncestor(entity))
			{
				continue;
			}
			const WorldTransform world{ ComputeWorldTransform(_world, EntityId{ raw }) };
			_dragEntries.push_back(GizmoDragEntry{ raw, ToLocalTransform(gizmoStart, world) });
			// 立ち上がり: **書き戻す前**の現在値(=ドラッグ開始前のローカル TRS)を送る。
			// 書き戻した後に読むと 1 フレームぶん動いた値になり、Undo が開始前へ戻らなくなる。
			SendGizmoTransform(raw, *transform, GizmoTransformPhase::Begin);
		}

		// 保険: 選択セットが空/全滅でもアンカーだけは動かせるようにする(単独選択と等価)。
		if (_dragEntries.empty())
		{
			if (TransformComponent* transform{ target->FindComponentByType<TransformComponent>() })
			{
				_dragEntries.push_back(GizmoDragEntry{ _gizmoTargetNative, WorldTransform{} });
				SendGizmoTransform(_gizmoTargetNative, *transform, GizmoTransformPhase::Begin);
			}
		}
	}

	void SceneSyncSubsystem::CommitGizmoDrag()
	{
		// 確定。EndPress は _dragging を即座に落とすので、このフレームのギズモは既に非ドラッグ。
		// エンティティには前フレームの書き戻し(=最終値)が入っているので、そこから読む。
		for (const GizmoDragEntry& entry : _dragEntries)
		{
			Entity* entity{ _world.GetEntity(EntityId{ entry.native }) };
			TransformComponent* transform{
				entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
			if (transform != nullptr)
			{
				SendGizmoTransform(entry.native, *transform, GizmoTransformPhase::Commit);
			}
		}
		_dragEntries.clear();
	}

	void SceneSyncSubsystem::SendGizmoTransform(
		const uint64_t nativeRaw, const TransformComponent& transform, const GizmoTransformPhase phase) const
	{
		// エディタが持つ id はエディタ採番。native raw をそのまま送ってはいけない。
		const uint64_t editorId{ ToEditorId(nativeRaw) };
		if (_link == nullptr || editorId == 0)
		{
			return; // エディタ由来でない entity(スクリプト生成等)は書き戻し先が無い
		}
		_link->SendTransformChanged(
			editorId,
			phase,
			transform.GetLocalTranslation(),
			transform.GetLocalRotation(),
			transform.GetLocalScale());
	}
}
