#include <ZnRenderer/RenderPipeline.h>
#include <ZnEditorRuntime/EditorPickingSubsystem.h>

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnEditorRuntime/EditorLinkSubsystem.h>
#include <ZnEditorRuntime/EditorRuntime.products.generated.h> // ProductTraits(Register/Send の型キー)
#include <ZnEditorRuntime/SceneSyncSubsystem.h>
#include <ZnEditorRuntime/ComponentEditVisualizerSubsystem.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>
#include <ZnRenderIntegration/RenderSceneBinder.h>

#include <cmath>

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogEditorPicking, Info, All);
	}

	EditorPickingSubsystem::EditorPickingSubsystem(EditorEngine& editor, ViewportContextRegistry& viewports,
		RenderSceneBinder& renderBinding, ViewportClientList& viewportClients, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _viewports{ viewports }
		, _renderBinding{ renderBinding }
		, _viewportClients{ viewportClients }
		, _tickScheduler{ tickScheduler }
	{
	}

	EditorPickingSubsystem::~EditorPickingSubsystem() = default;

	void EditorPickingSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Required<EditorLinkSubsystem>(); // 結果送信先
		builder.Required<SceneSyncSubsystem>();  // native → エディタ id の越境変換
		builder.Optional<ComponentEditVisualizerSubsystem>(); // クリック/Delete をコンポーネント編集のハンドルへ先に渡す
	}

	void EditorPickingSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_link = &collection.GetRequired<EditorLinkSubsystem>();
		_sceneSync = &collection.GetRequired<SceneSyncSubsystem>();
		_componentEdit = collection.Get<ComponentEditVisualizerSubsystem>();

		_pickTick.BindLambda([this](const TickInfo& info) { BridgePicking(info); });
		_pickTick.SetGroup(TickGroup::PreRender);
		_pickTick.SetDebugName(u8"EditorPicking.Bridge");
		_tickScheduler.Register(_pickTick);
	}

	void EditorPickingSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_pickTick);
		_componentEdit = nullptr;
		_sceneSync = nullptr;
		_link = nullptr;
	}

	void EditorPickingSubsystem::BridgePicking(const TickInfo& /*info*/)
	{
		// 全ペインの client を対象にする(4 分割時はどのペインの要求も同じブリッジで拾う。
		// 単面時は従来どおりメイン client 1 個のループ)。
		for (IViewportClient* const clientPtr : _viewportClients.Clients())
		{
			if (clientPtr == nullptr)
			{
				continue;
			}
			IViewportClient& client{ *clientPtr };

			// ビューポートで押されたエディタ向けショートカット(Ctrl+Z 等)の転送。埋め込みビューポートは
			// キーボードフォーカスがランタイム側にあり、そのままではエディタに届かないため id で送り返す。
			// (client と link を両方持つのがここなので同居。ピッキング同様の viewport → エディタ橋渡し)
			for (auto command{ client.TryConsumePendingEditorCommand() };
				command != IViewportClient::PendingEditorCommand::None;
				command = client.TryConsumePendingEditorCommand())
			{
				const char8_t* commandId{ nullptr };
				switch (command)
				{
				case IViewportClient::PendingEditorCommand::Undo: commandId = u8"Undo.Undo"; break;
				case IViewportClient::PendingEditorCommand::Redo: commandId = u8"Undo.Redo"; break;
				case IViewportClient::PendingEditorCommand::ToggleEditorIcons:
					commandId = u8"Viewport.ToggleEditorIcons"; // G キー(表示状態の真実はエディタ側)
					break;
				case IViewportClient::PendingEditorCommand::DeleteSelection:
					// コンポーネントの一部(スプラインの点など)を編集中なら、まずその visualizer へ(受けたらエンティティは消さない)。
					if (_componentEdit != nullptr && _componentEdit->HandleKey(Key::Delete))
					{
						break;
					}
					commandId = u8"Scene.Delete"; // Delete キー(選択とモデルの真実はエディタ側。C# SceneDeleteContribution の id と一致させる)
					break;
				case IViewportClient::PendingEditorCommand::TerrainBrushSmaller: commandId = u8"Terrain.BrushRadiusDown"; break;
				case IViewportClient::PendingEditorCommand::TerrainBrushLarger: commandId = u8"Terrain.BrushRadiusUp"; break;
				case IViewportClient::PendingEditorCommand::None: break;
				}
				if (commandId == nullptr)
				{
					continue;
				}
				_link->Send<EditorCommandMsg>([commandId](ProductBlobBuilder<EditorCommandMsg>& builder)
					{
						builder.Root().commandId = builder.AppendString(std::u8string_view{ commandId });
					});
			}

			// 「選択をフレーム」(F キー)。ビューポートにフォーカスがあれば client が OnKey で、Outliner/Details に
			// フォーカスがあればエディタが camera.frameselected 経由で要求を積む。ここで選択のワールド AABB を求め
			// (選択+World を持つ SceneSync が計算)、視線を保ったまま注視点へ寄る(要求した client のカメラ)。
			if (client.TryConsumePendingFrameSelected())
			{
				Vector3f center{};
				float radius{ 0.0f };
				if (_sceneSync != nullptr && _sceneSync->ComputeSelectionBounds(center, radius))
				{
					constexpr float kMinRadius{ 0.5f };       // 点/極小メッシュでもカメラが刺さらないよう下限を設ける
					constexpr float kFillMargin{ 1.2f };      // 画面いっぱいに詰めすぎない余白
					const float r{ radius < kMinRadius ? kMinRadius : radius };
					const float halfFov{ client.Camera().fovYRadians * 0.5f };
					const float sinHalf{ std::sin(halfFov) };
					const float distance{ (sinHalf > 0.001f ? r / sinHalf : r * 4.0f) * kFillMargin };
					client.FocusOn(center, distance);
					ZEN_LOG(LogEditorPicking, Info, u8"[Frame] center=({X},{Y},{Z}) r={R} dist={D}",
						center.GetX(), center.GetY(), center.GetZ(), r, distance);
				}
				else
				{
					ZEN_LOG(LogEditorPicking, Info, u8"[Frame] 選択が空 — フレーム対象なし");
				}
			}

			// 「選択を床へスナップ」(End キー)。経路は F と同じ。接地計算・書き戻し・Undo 用送信は SceneSync。
			if (client.TryConsumePendingSnapSelectionToFloor())
			{
				const uint32_t moved{ _sceneSync != nullptr ? _sceneSync->SnapSelectionToFloor() : 0u };
				ZEN_LOG(LogEditorPicking, Info, u8"[SnapToFloor] {Count} 件を接地", moved);
			}

			// GPU ピッキングの橋渡し: ビューポートクリック → 要求、完了した結果 → エディタへ送信。
			uint32_t pickX{ 0 };
			uint32_t pickY{ 0 };
			uint8_t pickModifiers{ 0 };
			// 要求と結果は viewport(ViewportContext)に置く(描画側の所有物を直接呼ばない)。
			// 要求は次の Extract がフレームパケットへ移し、結果は描画側が回収した後、フレーム駆動側が tick の頭でここへ配る。
			ViewportContext* const pickContext{ _viewports.get(client.Viewport()) };
			if (client.TryConsumePendingPick(pickX, pickY, pickModifiers))
			{
				if (_componentEdit != nullptr
					&& _componentEdit->HandleClick(client, static_cast<float>(pickX), static_cast<float>(pickY), pickModifiers))
				{
					// コンポーネント編集のハンドルに当たった = エンティティのピックはしない。
					ZEN_LOG(LogEditorPicking, Info, u8"[Pick] コンポーネント編集のハンドル ({X}, {Y})", pickX, pickY);
				}
				else
				{
					_pendingPickModifiers = pickModifiers; // 結果送信時に添える(同時 in-flight は直近優先で十分)
					if (pickContext != nullptr)
					{
						pickContext->RequestPick(pickX, pickY);
					}
					ZEN_LOG(LogEditorPicking, Info, u8"[Pick] 要求 ({X}, {Y}) mods={Mods}", pickX, pickY, pickModifiers);
				}
			}

			uint32_t pickingId{ 0 };
			if (pickContext != nullptr && pickContext->TryTakePickResult(pickingId))
			{
				// pickingId → native EntityHandle → エディタ採番 id へ越境変換して返す
				// (エディタは自分の id 空間でしか Entity を引けない)。0 = 何もない場所(エディタ側で選択解除)。
				const uint64_t nativeRaw{ _renderBinding.ResolvePickingId(pickingId) };
				const uint64_t editorId{ nativeRaw != 0 ? _sceneSync->ToEditorId(nativeRaw) : 0 };
				ZEN_LOG(LogEditorPicking, Info, u8"[Pick] 結果 pickingId={Id} native={Raw} editor={EditorId}",
					pickingId, nativeRaw, editorId);
				PickResultMsg pick{};
				pick.entityId = editorId;
				pick.modifiers = _pendingPickModifiers;
				_link->Send(pick);
			}
		}
	}
}
