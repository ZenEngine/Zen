#pragma once
#include <ZnEditorRuntime/EditorRuntimeApi.h>
#include <ZnEditorRuntime/EditorSubsystem.h>
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstdint>

namespace zen
{
	class RenderSystem;
	class RenderSceneBinder;
	class IViewportClient;
	class EditorLinkSubsystem;
	class SceneSyncSubsystem;

	/**
	* GPU ピッキングの橋渡しサブシステム。ビューポートクリック → ピック要求の発行、完了した結果の
	* pickingId → native EntityId → エディタ採番 id の越境変換 → エディタへの送信(PickResult)を担う。
	* tick 登録: PreRender ×1(SceneSync の後=依存トポロジ順で自然に後になる)。
	*/
	ZNCLASS()
	class ZNEDITORRUNTIME_API EditorPickingSubsystem final : public EditorSubsystem
	{
		ZEN_REFLECT_BODY()
	public:
		EditorPickingSubsystem(EditorEngine& editor, RenderSystem& renderSystem,
			RenderSceneBinder& renderBinding, IViewportClient& viewportClient, TickScheduler& tickScheduler);
		~EditorPickingSubsystem() override;

		void DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const override;
		void Initialize(EditorSubsystemCollection& collection) override;
		void Deinitialize() override;

	private:
		void BridgePicking(const TickInfo& info); // PreRender: 要求発行 + 完了結果の送信

		RenderSystem& _renderSystem;
		RenderSceneBinder& _renderBinding; // pickingId → native EntityId の解決
		IViewportClient& _viewportClient;
		TickScheduler& _tickScheduler;
		EditorLinkSubsystem* _link{ nullptr };      // Initialize で解決(Required 依存=初期化済み保証)
		SceneSyncSubsystem* _sceneSync{ nullptr };  // 同上(id の越境変換)
		uint8_t _pendingPickModifiers{ 0 }; // 直近のピック要求の修飾キー(結果送信時に添える)
		TickFunction _pickTick{};
	};
}
