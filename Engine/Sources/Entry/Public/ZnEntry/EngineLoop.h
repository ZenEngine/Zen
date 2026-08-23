#pragma once
#include <ZnAppCore/FrameLimiter.h>     // フレームペーシング(r.MaxFPS。メンバ=完全型が要る)
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/CameraState.h>       // game camera モードで使う解決済み CameraState(メンバ=完全型が要る)
#include <ZnEngine/Entity/WorldContext.h>
#include <functional>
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

		//--- 実行モード(PIE)の機構。policy(いつ play するか)は EditorRuntime の PlaySessionSubsystem が持ち、
		//    Launcher がこの機構へ結線する(UE の UWorld/UEngine の world 機構を UEditorEngine が呼ぶ形)。 ---
		/** GameWorld を EditorWorld から複製・生成し、per-world サブシステムを立てて実行モードへ切り替える。 */
		void EnterPlay();
		/** GameWorld を破棄して編集モードへ戻す(EditorWorld は play 中も無変更)。 */
		void ExitPlay();

		//--- 合成ルート(Launcher)向けのサービス参照。エディタ連携等の追加機能はこれらを使って
		//    TickScheduler / サブシステムへ外から結線する(EngineLoop は個別機能を知らない)。
		//    _tickScheduler/World 以外は PreInit 後に有効(前に呼ぶと assert)。 ---
		[[nodiscard]] TaskSystem& GetTaskSystem();
		[[nodiscard]] TickScheduler& GetTickScheduler() noexcept { return _tickScheduler; }
		// World は EditorWorld(authored)/GameWorld(play 中のみ)/ActiveWorld(表示中)を明示的に使い分ける。
		// 編集系(SceneSync/EditorPicking)は必ず EditorWorld、camera/描画ループは ActiveWorld。
		[[nodiscard]] World& GetEditorWorld() noexcept { return _worldContext.Editor(); }
		[[nodiscard]] World* GetGameWorld() noexcept { return _worldContext.Game(); } // 編集中は nullptr
		[[nodiscard]] World& GetActiveWorld() noexcept { return _worldContext.Active(); }
		[[nodiscard]] ResourceManager& GetResourceManager();
		// 描画結線は World の添付から引く: GetWorldRenderAttachment(GetEditorWorld()).Binding()
		// (ZnRenderIntegration/WorldRenderAttachment.h。「World が描画添付を持つ前提」を呼び出し側に明示する)
		[[nodiscard]] RenderSystem& GetRenderSystem();
		[[nodiscard]] IViewportClient& GetViewportClient();
		// ViewportContext のレジストリ(本クラス所有)。プレビュー等の追加 viewport はサブシステムが
		// ここへ emplace/erase する(EngineLoop は個別機能を知らない)。
		[[nodiscard]] ViewportContextRegistry& GetViewports() noexcept { return _viewports; }
		// 入力 fan-out と client 列挙(エディタブリッジが全ペインの pending 要求を消費する用)。
		[[nodiscard]] ViewportClientList& GetClientList() noexcept { return _clientList; }

	private:
		// per-world サブシステムの標準セットアップ(EditorWorld/GameWorld 共通=二重管理を避ける)。
		// Register と Initialize を分けるのは、EditorWorld が両者の間に ScriptComponentSink を
		// RegisterInstance で挟むため(GameWorld は連続で呼ぶだけ)。
		void RegisterWorldSubsystems(World& world);   // render→physics→anim を登録(破棄は逆順=render 最後)
		void InitializeWorldSubsystems(World& world); // Initialize+TaskSystem 注入+physics→描画 push 結線

		uint64_t _frameCount{ 0 };
		double _timeSeconds{ 0.0 }; // 起動からの経過秒(deltaSeconds の累積。ViewportContext へ float で配る)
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
		// EditorWorld(authored)+ GameWorld(play 中のみ)を束ねる。描画アスペクト(scene/bridge/binding)は
		// WorldRenderAttachment として各 World へ添付。現段階は GameWorld 未生成=Active は常に EditorWorld。
		WorldContext _worldContext{};
		// 開発用(--devpreview): 2 個目の World+描画添付+viewport で小窓合成を実証する(暫定。
		// マルチワールド/複数 viewport の土台確認 → UiViewport ウィジェット化で置き換え予定)。
		std::unique_ptr<World> _previewWorld{};
		ViewportId _previewViewportId{ ViewportId::invalid() };
		TickScheduler _tickScheduler{};               // フレーム位相スケジューラ(Tick 内のアンカーで駆動)
		ViewportId _mainViewportId{};
		// game camera モード(console: camera.game)で、アクティブ CameraComponent を毎フレーム解決して
		// ここへ書き、メインビューポートをこの CameraState へ向ける(OFF/カメラ無し時は自由カメラへ戻す)。
		CameraState _gameCamera{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
		// フレームペーシングの単一の決定点(r.MaxFPS)。vsync は窓ごとの Present に紐づくため複数
		// ウィンドウで直列化するが、これはループに 1 つなので窓が増えてもペースが変わらない。
		FrameRateLimiter _frameLimiter{ 0 };
	};
}
