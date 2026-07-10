#pragma once
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/Entity/World.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class RenderSystem;
	class GpuUploadManager;
	class RenderScene;
	class IViewportClient;
	class EditorLinkSubsystem;
	class ResourceManager;
	class SceneSyncWorldApplier;
	class RenderSceneBinder;

	class EngineLoop final
	{
	public:
		EngineLoop() = default;
		~EngineLoop();

		/**
		* ビューポートの視点/入力を司る client を注入する(PreInit より前に呼ぶ)。具象
		* (例: EditorViewportClient)は合成ルート=アプリ側が生成する。EngineLoop は基底のみ知る。
		*/
		void SetViewportClient(std::unique_ptr<IViewportClient> client);
		void SetEditorLink(EditorLinkSubsystem* link);

		void PreInit();
		void Tick();

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

	private:
		void ProcessEditorRuntimeMessages();

		uint64_t _frameCount{ 0 };
		uint8_t _pendingPickModifiers{ 0 }; // 直近のピック要求の修飾キー(結果送信時に添える)
		uint64_t _gizmoTargetNative{ 0 };   // ギズモのターゲット entity(native EntityId raw。0 = 非表示)
		// 自動化(CI/自動チューニング): --screenshot-frame=N [--screenshot-name=X] --exit-frame=M
		uint64_t _screenshotFrame{ 0 }; // 0 = 無効
		uint64_t _exitFrame{ 0 };       // 0 = 無効
		String _screenshotName{};
		bool _exitRequested{ false };
		std::unique_ptr<RenderSystem> _renderSystem{}; // レンダラのグローバルサービス(device 所有+シェーダ/マテリアルバッファ/ライティング PSO)
		std::unique_ptr<RenderScene> _scene{};         // 描画対象=render features の所有者(ループは feature を個別に知らない)
		std::unique_ptr<GpuUploadManager> _uploads{};  // GpuOnly リソースへのバッチ転送サービス(RenderCore。Retire/Flush は Tick が駆動)
		std::unique_ptr<ResourceManager> _resourceManager{};      // アセットの所有/解決(EngineLoop が所有・参照を渡す)
		std::unique_ptr<IViewportClient> _viewportClient{}; // 具象はアプリが注入(EngineLoop は基底のみ依存)
		ViewportClientList _clientList{};                   // 入力 fan-out + Update 駆動
		ViewportContextRegistry _viewports{};               // ViewportContext のレジストリ(注入=本クラス所有)
		World _world{};                               // シーン(配置 Entity)。描画へは RenderSceneBinder が push
		std::unique_ptr<RenderSceneBinder> _renderBinding{}; // World⇄RenderScene の結線(保持 handle の side table)
		std::unique_ptr<SceneSyncWorldApplier> _sceneSyncApplier{};
		EditorLinkSubsystem* _editorLink{};
		ViewportId _mainViewportId{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
	};
}
