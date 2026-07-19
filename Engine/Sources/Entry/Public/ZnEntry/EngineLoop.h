#pragma once
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/Entity/World.h>
#include <memory>
#include <cstdint>

namespace zen
{
	class TaskSystem;
	class RenderSystem;
	class RenderScene;
	class IViewportClient;
	class ResourceManager;
	class ScriptHost;
	class UiSystem;
	class UiWindow;

	namespace input
	{
		class InputSystem;
		class IGamepadDevice;
	}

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

		void PreInit();
		void Tick();

		/** UI・レンダラをデバイスより先に破棄する。ループ終了後に呼ぶこと。 */
		void Shutdown();

		[[nodiscard]] bool IsExitRequested() const;

		//--- 合成ルート(Launcher)向けのサービス参照。エディタ連携等の追加機能はこれらを使って
		//    TickScheduler / サブシステムへ外から結線する(EngineLoop は個別機能を知らない)。
		//    _tickScheduler/_world 以外は PreInit 後に有効(前に呼ぶと assert)。 ---
		[[nodiscard]] TaskSystem& GetTaskSystem();
		[[nodiscard]] TickScheduler& GetTickScheduler() noexcept { return _tickScheduler; }
		[[nodiscard]] World& GetWorld() noexcept { return _world; }
		[[nodiscard]] ResourceManager& GetResourceManager();
		// 描画結線は World の添付から引く: GetWorldRenderAttachment(GetWorld()).Binding()
		// (ZnRenderIntegration/WorldRenderAttachment.h。「World が描画添付を持つ前提」を呼び出し側に明示する)
		[[nodiscard]] RenderSystem& GetRenderSystem();
		[[nodiscard]] IViewportClient& GetViewportClient();

	private:
		uint64_t _frameCount{ 0 };
		// 自動化(CI/自動チューニング): --screenshot-frame=N [--screenshot-name=X] --exit-frame=M
		uint64_t _screenshotFrame{ 0 }; // 0 = 無効
		uint64_t _exitFrame{ 0 };       // 0 = 無効
		uint64_t _pickFrame{ 0 };       // 0 = 無効(--pick-frame 診断)
		String _screenshotName{};
		bool _exitRequested{ false };
		// TaskSystem は全サービスより前に宣言する(C++ の逆順破棄で最後に壊れる=Shutdown() の明示 join が
		// 漏れた場合でも、worker が参照する renderer/world より TaskSystem が長生きする保険)。
		std::unique_ptr<TaskSystem> _taskSystem{};
		// アクション入力ハブ+パッドデバイス(ポーリングはここの 1 箇所)。消費側(UI nav/viewport client)は
		// アクションを読むだけの非所有参照 — 参照を持つ _uiSystem/_viewportClient より先に宣言(=後に破棄)。
		std::unique_ptr<input::InputSystem> _inputSystem{};
		std::unique_ptr<input::IGamepadDevice> _gamepadDevice{};
		std::unique_ptr<RenderSystem> _renderSystem{}; // レンダラのグローバルサービス(device 所有+シェーダ/マテリアルバッファ/ライティング PSO)
		std::unique_ptr<ResourceManager> _resourceManager{};      // アセットの所有/解決(EngineLoop が所有・参照を渡す)
		std::unique_ptr<ScriptHost> _scriptHost{};                // C# スクリプティング(CoreCLR ホスト。起動失敗時は null=スクリプト無し運転)
		std::unique_ptr<IViewportClient> _viewportClient{}; // 具象はアプリが注入(EngineLoop は基底のみ依存)
		std::unique_ptr<UiSystem> _uiSystem{};              // ゲームUI(UiRoot 所有。binding flush→layout→paint を PreRender 後に駆動)
		std::shared_ptr<UiWindow> _mainWindow{};            // メインウィンドウ(UIビューポートサイズの取得元)
		ViewportClientList _clientList{};                   // 入力 fan-out + Update 駆動
		ViewportContextRegistry _viewports{};               // ViewportContext のレジストリ(注入=本クラス所有)
		World _world{}; // シーン(配置 Entity)。描画アスペクト(scene/bridge/binding)は WorldRenderAttachment として添付
		// 開発用(--devpreview): 2 個目の World+描画添付+viewport で小窓合成を実証する(暫定。
		// マルチワールド/複数 viewport の土台確認 → UiViewport ウィジェット化で置き換え予定)。
		std::unique_ptr<World> _previewWorld{};
		ViewportId _previewViewportId{ ViewportId::invalid() };
		TickScheduler _tickScheduler{};               // フレーム位相スケジューラ(Tick 内のアンカーで駆動)
		ViewportId _mainViewportId{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
	};
}
