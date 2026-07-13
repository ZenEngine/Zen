#include <ZnEditorRuntime/EditorPickingSubsystem.h>

#include <ZnCore/Logging/Log.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorPicking, Info, All);
	}

	EditorPickingSubsystem::EditorPickingSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
		RenderSceneBinder& renderBinding, IViewportClient& viewportClient, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _renderSystem{ renderSystem }
		, _renderBinding{ renderBinding }
		, _viewportClient{ viewportClient }
		, _tickScheduler{ tickScheduler }
	{
	}

	EditorPickingSubsystem::~EditorPickingSubsystem() = default;

	void EditorPickingSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 結果送信先
		builder.Required<SceneSyncSubsystem>();  // native → エディタ id の越境変換
	}

	void EditorPickingSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_sceneSync = &collection.GetRequired<SceneSyncSubsystem>();

		_pickTick.BindLambda([this](const TickInfo& info) { BridgePicking(info); });
		_pickTick.SetGroup(TickGroup::PreRender);
		_pickTick.SetDebugName(u8"EditorPicking.Bridge");
		_tickScheduler.Register(_pickTick);
	}

	void EditorPickingSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_pickTick);
		_sceneSync = nullptr;
		_link = nullptr;
	}

	void EditorPickingSubsystem::BridgePicking(const TickInfo& info)
	{
		// ビューポートで押されたエディタ向けショートカット(Ctrl+Z 等)の転送。埋め込みビューポートは
		// キーボードフォーカスがランタイム側にあり、そのままではエディタに届かないため id で送り返す。
		// (client と link を両方持つのがここなので同居。ピッキング同様の viewport → エディタ橋渡し)
		for (auto command{ _viewportClient.TryConsumePendingEditorCommand() };
			command != IViewportClient::PendingEditorCommand::None;
			command = _viewportClient.TryConsumePendingEditorCommand())
		{
			_link->SendEditorCommand(
				command == IViewportClient::PendingEditorCommand::Redo ? u8"Undo.Redo" : u8"Undo.Undo");
		}

		// GPU ピッキングの橋渡し: ビューポートクリック → 要求、完了した結果 → エディタへ送信。
		uint32_t pickX{ 0 };
		uint32_t pickY{ 0 };
		uint8_t pickModifiers{ 0 };
		if (_viewportClient.TryConsumePendingPick(pickX, pickY, pickModifiers))
		{
			_pendingPickModifiers = pickModifiers; // 結果送信時に添える(同時 in-flight は直近優先で十分)
			_renderSystem.GetRenderPipeline().RequestPick(pickX, pickY);
			ZEN_LOG(LogEditorPicking, Info, u8"[Pick] 要求 ({X}, {Y}) mods={Mods}", pickX, pickY, pickModifiers);
		}

		uint32_t pickingId{ 0 };
		if (_renderSystem.GetRenderPipeline().TryConsumePick(info.frameNumber, pickingId))
		{
			// pickingId → native EntityId → エディタ採番 id へ越境変換して返す
			// (エディタは自分の id 空間でしか Entity を引けない)。0 = 何もない場所(エディタ側で選択解除)。
			const uint64_t nativeRaw{ _renderBinding.ResolvePickingId(pickingId) };
			const uint64_t editorId{ nativeRaw != 0 ? _sceneSync->ToEditorId(nativeRaw) : 0 };
			ZEN_LOG(LogEditorPicking, Info, u8"[Pick] 結果 pickingId={Id} native={Raw} editor={EditorId}",
				pickingId, nativeRaw, editorId);
			_link->SendPickResult(editorId, _pendingPickModifiers);
		}
	}
}
