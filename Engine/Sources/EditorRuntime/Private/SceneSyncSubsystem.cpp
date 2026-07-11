#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include "SceneSyncWorldApplier.h"

#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEngine/Entity/Entity.h>
#include <ZnEngine/Entity/TransformComponent.h>
#include <ZnEngine/Entity/World.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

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

		_gizmoWriteBackTick.BindLambda([this](const TickInfo&) { WriteBackGizmoDrag(); });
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
						ZEN_LOG(LogSceneSync, Info, u8"[Selection] エディタから選択セットを受信: {Count} 件", count);

						// ギズモ連動: 末尾(=最後に選択された)から Transform を持つ entity をターゲットにする。
						_gizmoTargetNative = 0;
						for (auto it = entityRaws.rbegin(); it != entityRaws.rend(); ++it)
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
								TransformGizmo::Get().SetPosition(transform->GetLocalTranslation());
								TransformGizmo::Get().SetRotation(transform->GetLocalRotation());
								TransformGizmo::Get().SetScale(transform->GetLocalScale());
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
			TransformGizmo::Get().SetPosition(transform->GetLocalTranslation());
			TransformGizmo::Get().SetRotation(transform->GetLocalRotation());
			TransformGizmo::Get().SetScale(transform->GetLocalScale());
		}
	}

	void SceneSyncSubsystem::WriteBackGizmoDrag()
	{
		// ギズモのドラッグ書き戻し(描画=ギズモ Update の後): ドラッグ中はギズモ位置をエンティティへ反映し、
		// 描画側(メッシュ/アウトライン)を追従させる。
		// エディタへの transform 書き戻し(live 編集同期)は未実装=エディタ側の値は据え置き。
		if (_gizmoTargetNative == 0 || !TransformGizmo::Get().IsDragging())
		{
			return;
		}
		Entity* entity{ _world.GetEntity(EntityId{ _gizmoTargetNative }) };
		TransformComponent* transform{
			entity != nullptr ? entity->FindComponentByType<TransformComponent>() : nullptr };
		if (transform != nullptr)
		{
			// モードに関わらずギズモの transform 全体を反映(非ドラッグ中の追従で常に entity と一致
			// しているため、ドラッグで変わった成分だけが実質更新される)。
			transform->SetLocalTransform(TransformGizmo::Get().Position(),
				TransformGizmo::Get().Rotation(), TransformGizmo::Get().Scale());
			_renderBinding.SyncEntity(*entity, EntityId{ _gizmoTargetNative });
		}
	}
}
