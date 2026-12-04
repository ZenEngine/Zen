#pragma once
#include <ZnAppCore/FrameLimiter.h>     // フレームペーシング(r.MaxFPS。メンバ=完全型が要る)
#include <ZnCore/Hal/PlatformInstant.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Strings/String.h>
#include <ZnEngine/Tick/TickScheduler.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/ViewportContext.h>   // ViewportContextRegistry = dod::slot_map<ViewportContext>(完全型が要る)
#include <ZnEngine/ViewportId.h>
#include <ZnEngine/Entity/WorldContext.h>
#include <ZnCore/Functional/InplaceFunction.h>
#include <functional>
#include <memory>
#include <vector>
#include <cstdint>

namespace zen
{
	class TaskSystem;
	class FrameHandoff;
	struct FrameResults;
	class RenderSystem;
	class RenderScene;
	class IViewportClient;
	class GameViewportClient;
	class ResourceManager;
	class ScriptHost;
	class UiSystem;
	class UiWindow;

	namespace input
	{
		class IGamepadDevice;
		class KeyboardMouseBridge;
		class PlayerInput;
		class PlayerInputRegistry;
		class InputArbiter;
		struct PlayerInputDesc;
	}

	class EngineViewPresentation; // IViewPresentation の実装: 画面フェード + 見え方の先読み(Private/EngineViewPresentation.h)
	class FramePhaseTimer;        // フレーム位相ごとの CPU 時間の計測(Private/FramePhaseTimer.h)
	class WorldGameClock;

	/**
	* 合成ルート: エンジンのサービスを生成し(PreInit)、1 フレームの手順を決まった順に呼ぶ(Tick)。
	* ここが持つのは「何を・どの順に」だけ。機能の中身・コンソールコマンド・起動引数の解釈は機能側に置く(AGENTS.md §3)。
	* 実装は Private/EngineLoop*.cpp に分かれている:
	*   EngineLoop.cpp(Tick の手順)/ EngineLoopInit.cpp(PreInit の手順と Shutdown)/ EngineLoopWindow.cpp(窓・UI・入力の生成)/
	*   EngineLoopFrame.cpp(ゲーム側から描画側への受け渡し)/ EngineLoopPlay.cpp(Play の開始と終了)/ EngineLoopAutomation.cpp(無人実行)
	*/
	class EngineLoop final
	{
	public:
		EngineLoop();  // メンバの unique_ptr が前方宣言型を持つため .cpp で定義する(inline だと完全型の無い TU で落ちる)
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
		/**
		* 実行中のメインビューポートの所有者を切り替える。possess=true で実行側 client(GameViewportClient=
		* CameraDirector の確定視点+入力を全消費)、false で編集側 client(自由カメラ+編集操作)へ
		* 戻す(eject: 実行は続く)。EnterPlay が自動で possess し、ExitPlay が自動で戻す。console: play.eject。
		*/
		void PossessGameView(bool possess);
		/**
		* 実行側 client からの Stop 要求(Escape)の届け先。policy(PlaySession)を持つ合成ルートがここへ結ぶ
		* (未設定なら ExitPlay を直接呼ぶ=policy 無しのスタンドアロン運用)。
		*/
		void SetStopRequestHandler(InplaceFunction<void()> handler) { _onStopRequested = std::move(handler); }

		/**
		* デバッグ用 Pause/Step の状態(Docs/Design/PlayPause.md §10)。状態の真実はランタイム(GameWorld の時計)で、
		* 変化したときに <see cref="SetPlayStateNotifier"/> の届け先へ渡す(エディタのボタン表示用)。
		*/
		struct PlayStateInfo final
		{
			bool playing{ false };
			bool pauseRequested{ false };
			bool pauseEffective{ false }; // false かつ pauseRequested = 予約(準備完了で止まる)
			bool operator==(const PlayStateInfo&) const = default;
		};
		/** Pause/Step の状態が変わったときの届け先(合成ルートがエディタ連携へ結ぶ。未設定なら何もしない)。 */
		void SetPlayStateNotifier(InplaceFunction<void(const PlayStateInfo&)> notifier) { _onPlayStateChanged = std::move(notifier); }
		/**
		* Pause / Resume / Step の要求(コンソール play.pause 等と同じ pending 経路 = 次のフレーム先頭で時計へ反映)。
		* 検証ループの game.pause / game.resume / game.step(Docs/Design/GameVerificationLoop.md §2)が使う。
		*/
		void RequestPause();
		void RequestResume();
		void RequestSteps(uint32_t count);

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
		[[nodiscard]] ScriptHost* GetScriptHost() noexcept { return _scriptHost.get(); } // null = スクリプト無し運転
		// 描画結線は World の添付から引く: GetWorldRenderAttachment(GetEditorWorld()).Binding()
		// (ZnRenderIntegration/WorldRenderAttachment.h。「World が描画添付を持つ前提」を呼び出し側に明示する)
		[[nodiscard]] RenderSystem& GetRenderSystem();
		[[nodiscard]] IViewportClient& GetViewportClient();
		// ViewportContext のレジストリ(本クラス所有)。プレビュー等の追加 viewport はサブシステムが
		// ここへ emplace/erase する(EngineLoop は個別機能を知らない)。
		[[nodiscard]] ViewportContextRegistry& GetViewports() noexcept { return _viewports; }
		// 入力 fan-out と client 列挙(エディタブリッジが全ペインの pending 要求を消費する用)。
		[[nodiscard]] ViewportClientList& GetClientList() noexcept { return _clientList; }
		//--- ローカルプレイヤー入力(評価器+マッピング+デバイス割り当てをプレイヤー単位で所有。0=メインビューポート)。
		//    分割画面/追加ペインは AddPlayerInput でプレイヤーを増やし、ビューポート側がその番号で読む。
		//    コンテキストの供給はレベル/プレハブの PlayerInputComponent(WorldInputAttachment が play 開始で積む)。 ---
		[[nodiscard]] input::PlayerInput* GetPlayerInput(int32_t index) noexcept;
		[[nodiscard]] int32_t GetPlayerInputCount() const noexcept;
		int32_t AddPlayerInput(const input::PlayerInputDesc& desc); // 戻り値=プレイヤー番号

	private:
		// per-world サブシステムの標準セットアップ(EditorWorld/GameWorld 共通=二重管理を避ける)。
		// Register と Initialize を分けるのは、EditorWorld が両者の間に ScriptComponentSink を
		// RegisterInstance で挟むため(GameWorld は連続で呼ぶだけ)。
		void RegisterWorldSubsystems(World& world);   // render→physics→anim を登録(破棄は逆順=render 最後)
		void InitializeWorldSubsystems(World& world); // Initialize+TaskSystem 注入+physics→描画 push 結線

		//--- PreInit の段(EngineLoopInit.cpp / EngineLoopWindow.cpp)。呼ぶ順は PreInit に書いてある。 ---
		void InitCoreServices();
		void StartScriptHost();
		void CreateRenderSystem();
		void RegisterStandardSets();
		void LoadGameScripts();
		void InitEditorWorld();
		void ApplyStartupGameSetup();
		void CreateMainViewport();
		void CreateMainWindow();
		void CreateUiAndInput();
		void BindScriptInput();
		void BindUiRenderer();
		void CreateDevPreview();
		void BuildSceneLayer();

		//--- Tick の段(EngineLoop.cpp)。呼ぶ順は Tick に書いてある。 ---
		[[nodiscard]] uint64_t BeginTickRenderFrame();      // 戻り値 = 今 tick の描画フレーム番号
		[[nodiscard]] float AdvanceFrameTime();             // 戻り値 = 今 tick の deltaSeconds
		[[nodiscard]] bool BeginGameClockFrame(float deltaSeconds); // 戻り値 = ゲームがこのフレーム進むか(Pause 中は false)
		void EvaluateInput(float deltaSeconds, bool gameAdvancing);
		void ConsumePlayViewCommands();
		void FollowActiveSceneOnMainViewport();
		void PublishViewTimes(uint64_t renderFrameIndex);
		void TickConsoles();
		[[nodiscard]] bool CompleteDeferredFrame(bool deferConsume); // 戻り値 = 持ち越したフレームを今 tick で片付けた
		void FlushPendingDestroys();
		void VisualizeActiveWorld();
		void UpdateGizmo();
		void UpdateGameUi(float deltaSeconds);
		void PublishViewportDrawItems();
		void CloseOrCarryFrame(bool deferConsume);
		void EndFrameStats();

		//--- 無人実行(EngineLoopAutomation.cpp): --exec-at / --screenshot-* / --exit-frame / --pick-frame ---
		void ReadAutomationOptions();
		void RunExecAtCommands();
		void UpdateScreenshotAutomation();
		void UpdatePickDiagnostics();

		/** Play 中の GameWorld の時計(編集中は nullptr)。ExitPlay で時計ごと消えるので、保持せず使うたびに引く。 */
		[[nodiscard]] WorldGameClock* FindActiveGameClock();
		std::unique_ptr<FramePhaseTimer> _phaseTimer; // stats.FramePhases(コンストラクタで生成 = 常に有効)

		uint64_t _frameCount{ 0 };
		double _timeSeconds{ 0.0 }; // 起動からの経過秒(deltaSeconds の累積。ViewportContext へ float で配る)
		// 自動化(CI/自動チューニング): --screenshot-frame=N [--screenshot-name=X] --exit-frame=M
		uint64_t _screenshotFrame{ 0 }; // 0 = 無効
		uint64_t _exitFrame{ 0 };       // 0 = 無効
		uint64_t _pickFrame{ 0 };       // 0 = 無効(--pick-frame 診断)
		String _screenshotName{};
		// --screenshot-settle-frames=K: --screenshot-frame 以降、読み込み・ストリーミングが K フレーム続けて静かになってから撮る
		// (0 = 従来どおり指定フレームで撮る)。--screenshot-max-wait=F フレームで落ち着かなければ撮らずにエラーで終える。
		uint32_t _screenshotSettleFrames{ 0 };
		uint32_t _screenshotMaxWaitFrames{ 1800 };
		uint32_t _screenshotQuietFrames{ 0 };
		bool _screenshotDone{ false };
		bool _exitRequested{ false };
		// TaskSystem は全サービスより前に宣言する(C++ の逆順破棄で最後に壊れる=Shutdown() の明示 join が
		// 漏れた場合でも、worker が参照する renderer/world より TaskSystem が長生きする保険)。
		std::unique_ptr<TaskSystem> _taskSystem{};
		// アクション入力ハブ+パッドデバイス(ポーリングはここの 1 箇所)。消費側(UI nav/viewport client)は
		// アクションを読むだけの非所有参照 — 参照を持つ _uiSystem/_viewportClient より先に宣言(=後に破棄)。
		std::unique_ptr<input::IGamepadDevice> _gamepadDevice{};
		// キーボード/マウスの供給元(ウィンドウイベント → フレームごとの変化/量。各プレイヤーへ配る)。
		std::unique_ptr<input::KeyboardMouseBridge> _keyboardMouseBridge{};
		// ローカルプレイヤー台帳(0=メインビューポート)。評価/コンテキスト/デバイス割り当てはここに閉じる。
		// per-world の WorldInputAttachment が参照する(添付より長生き=World より先に宣言される必要はないが Shutdown 順に注意)。
		std::unique_ptr<input::PlayerInputRegistry> _playerInputs{};
		// 入力文脈の調停者(Docs/Design/Input.md)。World ごとの WorldInputAttachment が要求を宣言し、ここが台帳へ積み降ろしする。
		// 台帳より後に宣言(= 先に破棄。残った要求を台帳が生きている間に降ろす)。World より長生き。
		std::unique_ptr<input::InputArbiter> _inputArbiter{};
		std::unique_ptr<RenderSystem> _renderSystem{}; // レンダラのグローバルサービス(device 所有+シェーダ/マテリアルバッファ/ライティング PSO)
		std::unique_ptr<ResourceManager> _resourceManager{};      // アセットの所有/解決(EngineLoop が所有・参照を渡す)
		std::unique_ptr<ScriptHost> _scriptHost{};                // C# スクリプティング(CoreCLR ホスト。起動失敗時は null=スクリプト無し運転)
		std::unique_ptr<IViewportClient> _viewportClient{}; // 編集側 client(具象はアプリが注入。EngineLoop は基底のみ依存)
		// 実行側 client(EngineLoop 所有。EnterPlay で生成し、メインビューポートの所有者を編集側と交代する)。
		std::unique_ptr<GameViewportClient> _gameViewportClient{};
		bool _gameViewPossessed{ false };           // メインビューポートの所有者が実行側か
		InplaceFunction<void()> _onStopRequested{}; // 実行側 client の Stop 要求(Escape)→ policy へ
		InplaceFunction<void(const PlayStateInfo&)> _onPlayStateChanged{}; // Pause/Step の状態通知
		PlayStateInfo _lastPlayState{};             // 最後に通知した状態(変化時だけ通知する)
		void NotifyPlayStateIfChanged();
		std::unique_ptr<UiSystem> _uiSystem{};              // ゲームUI(UiRoot 所有。binding flush→layout→paint を PreRender 後に駆動)
		std::shared_ptr<UiWindow> _mainWindow{};            // メインウィンドウ(UIビューポートサイズの取得元)
		ViewportClientList _clientList{};                   // 入力 fan-out + Update 駆動
		std::unique_ptr<EngineViewPresentation> _viewPresentation{}; // スクリプト/コンソールから見える見せ方の口
		ViewportContextRegistry _viewports{};               // ViewportContext のレジストリ(注入=本クラス所有)
		// フレームパケット(描画フレーム 1 回ぶんのゲーム側 → 描画側の受け渡し。RenderThread_WorldPartition_FastGeo_Review.md §7-5)。
		std::unique_ptr<FrameHandoff> _frameHandoff{};
		std::vector<ViewportDrawItem> _framePacketDrawItems{}; // 組み立ての作業領域(毎フレームの確保を避ける)
		std::unique_ptr<FrameResults> _frameResults{};         // 描画側 → ゲーム側の結果を集める作業用(DeliverFrameResults)
		/**
		* **Extract**: ゲーム側 → 描画側の受け渡しを行う唯一の点(描画発行の直前)。保持型シーンへの変更(FlushChangedEntities)・
		* 毎フレームの入力(スキニング)・フレームパケットの組み立てと公開・積まれた転送の submit をここで行う。
		*/
		void ExtractFrame(float deltaSeconds, uint64_t renderFrameIndex, bool refreshViewFrameIndex);
		/** OS メッセージのポンプと描画(公開済みのフレームパケットを消費する)。 */
		void RenderPublishedFrame(bool pumpMessages = true);

		//--- sim と描画を重ねる(r.FramePacket.Overlap。RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 7)---
		struct RenderChain; // 描画の連鎖を走らせるスレッドと、その受け渡しの状態(Private/EngineLoopRenderChain.h)
		std::unique_ptr<RenderChain> _renderChain{};
		bool _renderChainKicked{ false }; // 公開したフレームの描画を連鎖へ渡した(次の同期点の頭で完了を待って後始末する)
		/** 公開済みのフレームの描画を、描画の連鎖(別のスレッド)へ渡す。UI の構築はここ(ゲーム側)で済ませる。 */
		void KickRenderChain();
		/** 描画の連鎖が手持ちのフレームを処理し終えるまで待つ(渡していなければ何もしない。何度呼んでもよい)。 */
		void WaitRenderChain();
		/** 渡したフレームの描画の完了を待ち、計測を締める。 */
		void FinishRenderChainFrame();
		/**
		* 次の tick へ持ち越した公開済みのフレーム(検証モード / 重ねるモード)を**片付ける**: 描画を終わらせ(連鎖へ渡してあれば待つ。
		* 渡していなければここで描く)、退役させ、次の描画フレームを開く。片付いた後は「描画は止まっていて、次の描画フレームが開いている」
		* = 同期点の窓 / バリアへ入ってよい状態。呼ぶのは (1) 同期点の頭(毎 tick)、(2) フレームの途中で窓 / バリアを開く経路
		* (RenderSceneWriteGate の待ち。プレビューの flush・viewport や World の寿命操作)。持ち越したフレームが無ければ何もしない。
		*/
		void CompletePublishedFrame(bool pumpMessages);
		bool _publishedFramePending{ false };       // 公開済みのフレームを次の tick へ持ち越している
		bool _completingPublishedFrame{ false };    // CompletePublishedFrame の実行中(中から開く窓 / バリアで再入しない)
		bool _completedPublishedFrameThisTick{ false }; // 今 tick の中で、持ち越したフレームを片付けた(Extract が描画フレーム番号を取り直す)
		bool _pumpedMessagesThisTick{ false };      // 今 tick の OS メッセージの処理を済ませた
		/**
		* 描画側が回収した結果(ピック・撮影)を集めて、宛先の ViewportContext へ配る。**描画側 → ゲーム側の結果が越える唯一の点**。
		* 描画が走っていない時(tick の頭。重ねる段では同期点の頭)に 1 回呼ぶ。
		*/
		void DeliverFrameResults();
		/** 描画フレームが閉じた後: 描画側の参照を外して退役させる。discard = 描かずに捨てる(終了時。未適用の変更があってもよい)。 */
		void RetireFramePacket(bool discard = false);
		// EditorWorld(authored)+ GameWorld(play 中のみ)を束ねる。描画アスペクト(scene/bridge/binding)は
		// WorldRenderAttachment として各 World へ添付。現段階は GameWorld 未生成=Active は常に EditorWorld。
		WorldContext _worldContext{};
		// 開発用(--devpreview): 2 個目の World+描画添付+viewport で小窓合成を実証する(暫定。
		// マルチワールド/複数 viewport の土台確認 → UiViewport ウィジェット化で置き換え予定)。
		std::unique_ptr<World> _previewWorld{};
		ViewportId _previewViewportId{ ViewportId::invalid() };
		TickScheduler _tickScheduler{};               // フレーム位相スケジューラ(Tick 内のアンカーで駆動)
		ViewportId _mainViewportId{};
		PlatformInstant _lastTickTime{ PlatformInstant::Now() };
		// フレームペーシングの単一の決定点(r.MaxFPS)。vsync は窓ごとの Present に紐づくため複数
		// ウィンドウで直列化するが、これはループに 1 つなので窓が増えてもペースが変わらない。
		FrameRateLimiter _frameLimiter{ 0 };
	};
}
