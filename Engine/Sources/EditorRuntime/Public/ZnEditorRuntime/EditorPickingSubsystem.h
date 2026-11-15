#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportId.h>

#include <cstdint>

namespace zen
{
	class RenderSystem;
	class RenderSceneBinder;
	class IViewportClient;
	class ViewportClientList;
	class EditorLinkSubsystem;
	class SceneSyncSubsystem;
	class ComponentEditVisualizerSubsystem;

	/**
	* GPU ピッキングの橋渡しサブシステム。ビューポートクリック → ピック要求の発行、完了した結果の
	* pickingId → native EntityHandle → エディタ採番 id の越境変換 → エディタへの送信(PickResult)を担う。
	* client は ViewportClientList の全登録分を対象にする(4 分割ペインのどこをクリックしても選択が届く。
	* 各 client のピックは自分の viewport 専属パイプラインへ発行する)。
	* tick 登録: PreRender ×1(SceneSync の後=依存トポロジ順で自然に後になる)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API EditorPickingSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		EditorPickingSubsystem(EditorEngine& editor, ViewportContextRegistry& viewports,
			RenderSceneBinder& renderBinding, ViewportClientList& viewportClients, TickScheduler& tickScheduler);
		~EditorPickingSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

	private:
		void BridgePicking(const TickInfo& info); // PreRender: 要求発行 + 完了結果の送信

		ViewportContextRegistry& _viewports; // ピックの要求を置く先・結果を受け取る先(viewport ごと)
		RenderSceneBinder& _renderBinding; // pickingId → native EntityHandle の解決
		ViewportClientList& _viewportClients; // 全ペインの client(pending 要求の消費対象)
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };      // Initialize で解決(Required 依存=初期化済み保証)
		SceneSyncSubsystem* _sceneSync{ nullptr };  // 同上(id の越境変換)
		ComponentEditVisualizerSubsystem* _componentEdit{ nullptr }; // Optional(クリック/Delete をコンポーネント編集のハンドルへ先に渡す)
		uint8_t _pendingPickModifiers{ 0 }; // 直近のピック要求の修飾キー(結果送信時に添える)
		TickFunction _pickTick{};
	};
}
