#include <ZnEntry/EngineLoop.h>
#include "EngineLoopLog.h"
#include "EffectConsole.h"
#include "EngineConsole.h"
#include "FramePhaseTimer.h"
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnAppCore/Window.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Profiling/Profiler.h>
#include <ZnCore/Tasks/TaskSystem.h>
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Debug/ComponentVisualizer.h>
#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/RenderViewBuilder.h>
#include <ZnInput/Gamepad.h>
#include <ZnInput/KeyboardMouseBridge.h>
#include <ZnInput/PlayerInput.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnRenderCore/DebugDraw.h>
#include <ZnRenderCore/RenderPhaseStats.h>
#include <ZnRenderCore/RenderView.h>
#include <ZnRenderCore/TransformGizmo.h>
#include <ZnRenderIntegration/FramePacket.h>
#include <ZnRenderIntegration/WorldRenderAttachment.h>
#include <ZnRenderer/RenderScene.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnRenderer/RenderSystem.h>
#include <ZnUi/UiApplication.h>
#include <ZnUi/UiRenderer.h>
#include <ZnUi/UiSystem.h>
#include <ZnUi/Widgets/UiWindow.h>
#include <algorithm>
#include <cmath>
#include <memory>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY(LogEngineLoop);

	namespace
	{
		// フレームレート上限(0=無制限)。**ペーシングの単一の決定点**で、既定の vsync OFF(r.VSync)と対。
		// vsync は窓ごとの Present に紐づくため、ウィンドウが増えると vblank 待ちが直列化してフレーム
		// レートが落ちる。ループに 1 つのリミッタなら窓数に依存しない。
		CVarInt GCVarMaxFps{ u8"r.MaxFPS", 120,
			u8"フレームレート上限(0=無制限)。ペーシングはこれが担う(r.VSync は既定 OFF)" };

		// デバッグ用: TaskGroup/ParallelFor を fork せず呼び出しスレッドで inline 実行する
		// (データ競合の切り分け・決定的な再現用。tick 並列/collect 並列/並列記録が一括で単一スレッド化)。
		CVarBool GCVarTaskSingleThreaded{ u8"task.SingleThreaded", false,
			u8"並列ジョブ(TaskGroup/ParallelFor)を単一スレッドで inline 実行: 0=Off 1=On(デバッグ用)" };

		// 自動検証用: 壁時計の代わりに固定の時間刻みでフレームを進める(> 0 のとき)。同じフレーム番号で撮った画像が
		// 実行ごとの速さに左右されない(水面・風・雲などの時間で動く表現が同じ時刻になる)。0 = 壁時計(既定)。
		CVarFloat GCVarFixedDeltaSeconds{ u8"app.FixedDeltaSeconds", 0.0f,
			u8"固定の時間刻み(秒)。> 0 で壁時計の代わりに使う(自動検証・画像比較用)。0 = 壁時計" };

		// フレーム位相の CPU 時間内訳(ゲームスレッド上の壁時計)。sim/render パイプライン化の利得見積り用:
		// 重ねられる上限は min(Sim, Render)。N>0 で N フレームごとに平均/最大をログへ出す(全構成で有効)。
		// Tracy 有効時は同じ値をフレームごとに plot する("Phase * ms")。
		// 同じ間隔で GPU 壁時計(RenderGraphProfiler::GetLatestGpuFrameMs)も [GpuFrame] 行に出す。CPU 律速のシーンでは
		// GPU 側の利得がフレーム時間に出ないため、GPU は別に見る(Docs/Design/VeniceGpuGapPlan.md §0)。
		CVarInt GCVarStatsFramePhases{ u8"stats.FramePhases", 0,
			u8"フレーム位相の CPU 時間内訳を N フレームごとにログ出力(0=Off)" };

		// 検証モード(RenderThread_WorldPartition_FastGeo_Review.md §7-5 の段 3): 公開したフレームパケットを、次の tick の sim の後に消費する。
		// スレッドは増やさない。「公開後にゲーム側が進んでも描画が壊れない」を確かめるためのスイッチで、表示は 1 フレーム遅れる。
		CVarInt GCVarFramePacketDeferConsume{ u8"r.FramePacket.DeferConsume", 0,
			u8"フレームパケットを次の tick の sim の後に消費する(検証用。0=Off / 1=On。表示が 1 フレーム遅れる)" };

		// sim と描画を重ねる(§7-5 の段 7。モデル A): フレーム N の描画を別のスレッド(描画の連鎖)で走らせ、その間にフレーム N+1 の
		// sim を進める。ゲーム側は同期点 N+1 の頭で描画 N の完了を待つ。順序は r.FramePacket.DeferConsume と同じで、描画が並行になる。
		// 既定は Off(今までどおり、同じスレッドで公開の直後に描く)。
		CVarInt GCVarFramePacketOverlap{ u8"r.FramePacket.Overlap", 0,
			u8"フレーム N の描画と、フレーム N+1 の sim を並行に走らせる(0=Off / 1=On。表示は 1 フレーム遅れる)" };

		// 描画シーンへの**窓外書き込み**(同期点の外でのゲーム側書き込み)を site 別に N フレームごとにログへ出す。
		// RenderThread 化の前に同期点へ寄せる(または描画側の所有へ移す)対象の洗い出し用。
		// 描画中(freeze)の書き込みはこれとは別に常時 assert(RenderSceneWriteGate)。
		CVarInt GCVarStatsSceneWrites{ u8"stats.SceneWrites", 0,
			u8"ゲーム側からの描画側の利用を site 別に N フレームごとにログ出力(0=Off)。窓外書き込みと、同期点の窓の中の読み書き(§7-7 の基準 1)" };

		void ReportOutOfWindowSceneWrites(const uint64_t frameCount)
		{
			const int32_t interval{ GCVarStatsSceneWrites.Get() };
			// 窓の中の利用は、この統計を出す間だけ数える(呼び出しの多い入口の負荷を既定で 0 にする)。
			RenderSceneWriteGate::SetInWindowCounting(interval > 0);
			if (interval <= 0 || frameCount % static_cast<uint64_t>(interval) != 0)
			{
				return;
			}
			RenderSceneWriteGate::SiteCount sites[96]{};
			const size_t count{ RenderSceneWriteGate::ConsumeOutOfWindowWrites(sites, std::size(sites)) };
			if (count == 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneWrites] 直近 {Frames}f: 窓外書き込みなし", interval);
			}
			for (size_t i{ 0 }; i < count; ++i)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneWrites] 直近 {Frames}f: {Site} x{Count}",
					interval, sites[i].site, sites[i].count);
			}
			// 同期点の窓の中で、ゲーム側が描画側の持ち物を読み書きした回数(待たない形 = モデル B では 0 にする物。§7-7 の段 B0)。
			const size_t windowCount{ RenderSceneWriteGate::ConsumeInWindowAccesses(sites, std::size(sites)) };
			if (windowCount == 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: 窓の中の描画側の利用なし", interval);
			}
			uint64_t total{ 0 };
			for (size_t i{ 0 }; i < windowCount; ++i)
			{
				total += sites[i].count;
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: {Site} x{Count}",
					interval, sites[i].site, sites[i].count);
			}
			if (windowCount != 0)
			{
				ZEN_LOG(LogEngineLoop, Info, u8"[SceneAccess] 直近 {Frames}f: 合計 {Sites} か所 / {Total} 回", interval, windowCount, total);
			}
		}
	}

	void EngineLoop::SetViewportClient(std::unique_ptr<IViewportClient> client)
	{
		_viewportClient = std::move(client);
	}

	// 1 フレームの手順。上から順に実行する(順序が契約。各段階の中身はそれぞれの関数)。
	//   BeginFrame → Sim(FrameBegin / 入力 / Update / 自動化 / PreRender)→ 同期点 → PreDraw → Extract → Render → PostRender
	// 位相の区切り(stats.FramePhases)の意味は FramePhaseTimer.h。
	void EngineLoop::Tick()
	{
		// フレームペーシングの起点。フレーム末の Wait() がここから 1/MaxFPS 秒の地点まで待つ。
		const auto maxFps{ GCVarMaxFps.Get() };
		_frameLimiter.SetRate(maxFps > 0 ? static_cast<uint32_t>(maxFps) : 0u);
		_frameLimiter.Start();

		// ---- BeginFrame: 描画フレームを開き、描画側が回収した結果を配る ----
		const uint64_t renderFrameIndex{ BeginTickRenderFrame() };

		// デバッグ切替(task.SingleThreaded)をフレーム境界で TaskSystem へ反映する。
		if (_taskSystem)
		{
			_taskSystem->SetSingleThreaded(GCVarTaskSingleThreaded.Get());
		}

		// フレーム時刻は先頭で 1 回だけ計測し、全位相が同一の dt/frameNumber を共有する。
		const float deltaSeconds{ AdvanceFrameTime() };
		const TickInfo tickInfo{ .deltaSeconds = deltaSeconds, .frameNumber = _frameCount };

		// ---- Sim ----
		// 非同期ロード完了の適用(ローダスレッドの decode 済み Resource を正本へ登録)。FrameBegin より前=
		// 同フレームの SceneSync/遅延解決が新しい正本を見られる。
		_phaseTimer->Begin(FramePhase::Sim);
		if (_resourceManager)
		{
			_resourceManager->PumpLoads();
		}

		// FrameBegin: 外部入力の取り込み(エディタ等)。アップロード Flush 前=ここで積んだ GPU 転送は
		// 同フレームで届く。
		_tickScheduler.Tick(TickGroup::FrameBegin, tickInfo);

		const bool gameAdvancing{ BeginGameClockFrame(deltaSeconds) };
		EvaluateInput(deltaSeconds, gameAdvancing);

		// client(CameraState)を更新する。RenderView は描画時に ViewportContext がサイズ確定後に生成する。
		_clientList.Update(deltaSeconds);

		// Update: ゲーム/カメラ更新の位相。
		_tickScheduler.Tick(TickGroup::Update, tickInfo);

		ConsumePlayViewCommands();
		// 視点の確定(client の LateUpdate = CameraDirector::Advance)は PreRender tick の**後**(下)。C# の PreRender 位相
		// (カメラ追従)が書いたカメラ Entity の transform を同じフレームで写すため(PhysicsDisplayInterpolation.md D6)。
		FollowActiveSceneOnMainViewport();
		PublishViewTimes(renderFrameIndex);

		// 開発用のコンソール(effect.spawn の周回・camera.spin)と自動化(--exec-at / --screenshot-frame / --exit-frame / --pick-frame)。
		TickConsoles();
		RunExecAtCommands();
		UpdateScreenshotAutomation();
		if ((_exitFrame != 0 && _frameCount >= _exitFrame) || IsAppQuitRequested())
		{
			_exitRequested = true;
		}
		UpdatePickDiagnostics();

		// PreRender: 描画発行の直前=CPU 状態が今フレームの描画へ反映される最終点
		// (ギズモ追従・ピック橋渡し等のエディタ連携はサブシステムがここに登録する)。
		_tickScheduler.Tick(TickGroup::PreRender, tickInfo);

		// LateUpdate: ワールドから視点を解決する client(実行側=CameraDirector の Frame を読む)の更新。
		// Update 位相と PreRender 位相の後=今フレームのゲーム/物理移動と、C# PreRender のカメラ追従を反映した視点で描く
		// (以前は Update の直後で、PreRender で動くカメラ追従を 1 フレーム遅れで写していた。PhysicsDisplayInterpolation.md D6)。
		// エンジンは C# を知らない: スクリプトはカメラエンティティの transform を動かす/Director へ「どれを映すか」を
		// 指示するだけ、client は確定 Frame を読むだけ。
		_clientList.LateUpdate(deltaSeconds);
		// 視点の不連続(カメラカット/テレポート)は、Extract が視点と一緒に各 viewport の client から読む
		// (ViewportContext::ConsumeCameraCut。番号の真実は client=Director の Frame。連続ブレンドでは進まない)。

		// ---- 検証モード(r.FramePacket.DeferConsume。§7-5 の段 3): 前の tick で公開したフレームパケットを、今 tick の sim の後に消費する ----
		// スレッドは増やさずに「公開した後にゲーム側が 1 フレーム進んでも、描画が壊れない」を確かめる。位置は sim の全位相の後・
		// 同期点(遅延破棄の flush と Extract)の前 = 重ね方のモデル A(描画 N が終わってから同期点 N+1 に入る)と同じ順。
		// 公開済みのパケットが残っていれば、CVar に関わらず先に消費する(モードを切った tick の持ち越しぶん)。
		// 重ねるモード(r.FramePacket.Overlap)は、同じ順序のまま、描画 N を別のスレッドで sim N+1 と並行に走らせる。
		// ここ(同期点 N+1 の頭)では、走らせる代わりに完了を待つ。
		const bool overlap{ GCVarFramePacketOverlap.Get() != 0 };
		const bool deferConsume{ overlap || GCVarFramePacketDeferConsume.Get() != 0 };
		const bool consumedDeferred{ CompleteDeferredFrame(deferConsume) };

		// ---- 同期点: 全位相で要求された破棄をまとめて実行する(描画へ渡す前)----
		FlushPendingDestroys();

		// ---- PreDraw: ゲーム側の、描画へ渡す物の準備(可視化・ギズモ・ゲーム UI・viewport の矩形)----
		// ここまでがゲーム側の仕事。描画シーンにも描画側の状態にも書かない(下の Extract がまとめて渡す)。
		_phaseTimer->Begin(FramePhase::PreDraw);
		VisualizeActiveWorld();
		UpdateGizmo();
		UpdateGameUi(deltaSeconds);
		PublishViewportDrawItems();

		// ---- Extract: ゲーム側 → 描画側の受け渡しはここだけ(ExtractFrame)----
		// 全位相の更新(カメラ LateUpdate・PreRender のプレビュー/サムネイル更新・上の PreDraw)より後・描画発行より前。
		// 以後、描画(UiRenderer → RenderViewport)はフレームパケットと描画側の状態だけを読む。
		_phaseTimer->Begin(FramePhase::Extract);
		// 描画フレーム番号は今の値を渡す(検証モードで先に消費した tick では、tick の先頭より 1 つ進んでいる)。
		ExtractFrame(deltaSeconds, _renderSystem ? _renderSystem->RenderFrameIndex() : renderFrameIndex, consumedDeferred);

		// OSメッセージのポンプと描画処理を実行(検証モードでは次の tick の sim の後まで遅らせる)。
		if (overlap)
		{
			KickRenderChain(); // 重ねるモード: このフレームの描画を描画の連鎖へ渡す。以後、次の同期点の頭まで描画側の状態に触らない
		}
		else if (!deferConsume)
		{
			RenderPublishedFrame(/*pumpMessages=*/!_pumpedMessagesThisTick);
			_pumpedMessagesThisTick = true;
		}
		// PostRender: 描画発行の後(readback 消費・World への書き戻し)。
		_phaseTimer->Begin(FramePhase::PostRender);
		_tickScheduler.Tick(TickGroup::PostRender, tickInfo);

		// 描画アスペクトのフレーム末処理(prevTransform 追従 + retire 済み旧 GPU 実体の破棄)は描画側の
		// RenderSystem::EndRenderFrame(UiApplication::Tick の末尾)が全シーン分を行う。ここには無い。

		// 参照ゼロになった非正本 Resource(CPU データ)の回収。
		if (_resourceManager)
		{
			_resourceManager->CollectGarbage();
		}

		CloseOrCarryFrame(deferConsume);
		EndFrameStats();

		// フレームペーシング(r.MaxFPS)。vsync ではなくここで 1 回だけ待つので、ウィンドウが
		// 何枚あってもペースは変わらない。フレームマークより前 = 待ち時間もフレーム時間に含める
		// (stats.FPS が実際の表示レートを示す)。
		{
			ZEN_PROFILE_ZONE_NAMED("FrameLimiter");
			_frameLimiter.Wait();
		}

		ZEN_PROFILE_FRAME_MARK(); // Engine/RHIのフレーム境界をTracyへ通知する。
		++_frameCount;
	}

	uint64_t EngineLoop::BeginTickRenderFrame()
	{
		// 描画フレームを開く(Device のフレーム進行・アップロードページ回収・ピック結果の回収は RenderSystem が所有。
		// ここは Device を直接進めない)。閉じるのは描画側(UiRenderer::EndFrame → RenderSystem::EndRenderFrame)。
		// 位置が tick の先頭なのは暫定(RenderSystem::BeginRenderFrame のコメント参照)。
		_phaseTimer->Begin(FramePhase::BeginFrame);
		// sim と描画を重ねるモードで、前の tick のフレームを描画の連鎖が処理している間は、描画側の状態に触らない
		// (描画フレームを開く・結果を配るのは、同期点の頭で描画の完了を待った後 = FinishRenderChainFrame の後)。
		// OS メッセージは、ここ(ウィンドウのスレッド)で処理する: 入力が今 tick の sim に届く。リサイズなどの寿命操作はバリアが描画を待つ。
		_completedPublishedFrameThisTick = false;
		_pumpedMessagesThisTick = false;
		if (GCVarFramePacketOverlap.Get() != 0)
		{
			(void)UiApplication::GetInstance()->PumpMessages();
			_pumpedMessagesThisTick = true;
		}
		if (_renderChainKicked)
		{
			// 描画の連鎖が走っている: 描画側の状態に触らない。
		}
		else if (_renderSystem)
		{
			// 遅らせて消費する検証モード(r.FramePacket.DeferConsume)では、前の tick の描画の直後に次の描画フレームを開いてある。
			if (!_renderSystem->IsInRenderFrame())
			{
				_renderSystem->BeginRenderFrame();
			}
			// 描画側が回収した結果(ピック・撮影)を宛先の ViewportContext へ配る。描画側 → ゲーム側が越える唯一の点(描画は走っていない)。
			DeliverFrameResults();
		}
		// 描画フレーム番号(view.FrameIndex / 履歴パリティ / readback リング / binder の BeginFrame が使う系列)。
		// sim フレーム番号(_frameCount = tick 数)とは別系列: 描画を発行しなかった tick では進まない。
		// (描画の連鎖が走っている間は読まない。この値を使うのは描画側が無い時の代替だけ。)
		return _renderSystem && !_renderChainKicked ? _renderSystem->RenderFrameIndex() : _frameCount;
	}

	float EngineLoop::AdvanceFrameTime()
	{
		const float fixedDeltaSeconds{ GCVarFixedDeltaSeconds.Get() };
		// 撮影の待ち合わせ中(--screenshot-settle-frames。--screenshot-frame 以降・撮るまで)は時刻を進めない:
		// 読み込みが落ち着くまでの待ち時間が実行ごとに違っても、撮影時のシミュレーション時刻は同じになる。
		const bool holdingForScreenshot{ _screenshotSettleFrames != 0 && _screenshotFrame != 0 && !_screenshotDone
			&& _frameCount >= _screenshotFrame };
		const float deltaSeconds{ holdingForScreenshot ? 0.0f
			: fixedDeltaSeconds > 0.0f ? fixedDeltaSeconds : static_cast<float>(_lastTickTime.ElapsedAsSeconds()) };
		_lastTickTime = PlatformInstant::Now();
		_timeSeconds += deltaSeconds;
		return deltaSeconds;
	}

	bool EngineLoop::BeginGameClockFrame(const float deltaSeconds)
	{
		// デバッグ用 Pause/Step(Docs/Design/PlayPause.md §2): コマンドを反映してから、このフレームを進めるかと
		// Step の消費を確定する(FrameBegin で play が始まった場合も、このフレームから時計が働く)。
		// ExitPlay(Update 中の Stop 要求)で時計ごと消え得るので、ポインタは使うたびに引き直す。
		ApplyGamePauseRequests(FindActiveGameClock());
		if (WorldGameClock* const clock{ FindActiveGameClock() })
		{
			clock->BeginFrame(deltaSeconds);
		}
		// 止まったフレームでは、ゲーム用の入力評価とゲーム UI の入力配送を行わない(PlayPause.md §9)。
		// 押した瞬間の判定に使う前回状態が「最後に進めたフレーム」のまま残り、Step で差が出る。
		return !_worldContext.IsPlaying() || IsGameAdvancing(*_worldContext.Game());
	}

	void EngineLoop::EvaluateInput(const float deltaSeconds, const bool gameAdvancing)
	{
		// アクション入力の評価(パッドポーリング→アクション状態更新)。フレームで 1 回だけ。
		// UI 配送(nav アクション消費)とカメラ更新(_clientList.Update)より前に置く。
		{
			// 物理デバイスの状態はここで 1 回だけ採り、各プレイヤーが自分の割り当て分を流し込んで評価する。
			input::GamepadState pads[8]{};
			if (_gamepadDevice)
			{
				for (uint8_t deviceIndex{ 0 }; deviceIndex < static_cast<uint8_t>(std::size(pads)); ++deviceIndex)
				{
					const bool connected{ _gamepadDevice->Poll(deviceIndex, pads[deviceIndex]) };
					pads[deviceIndex].connected = connected && pads[deviceIndex].connected;
				}
			}
			if (_playerInputs && gameAdvancing)
			{
				// Step のフレームは Step 幅で評価する(長押しの経過時間は進めた分だけ進む)。
				const float inputDelta{ _worldContext.IsPlaying()
					? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds };
				_playerInputs->ForEach([&](input::PlayerInput& player)
				{
					player.Tick(inputDelta, _keyboardMouseBridge.get(), Span<const input::GamepadState>{ pads, std::size(pads) });
				});
			}
			if (_keyboardMouseBridge)
			{
				// 全プレイヤーへ配り終えたので変化/量をクリア(押下状態は保持)。止まったフレームも毎フレーム捨てる
				// (Pause 中のマウス移動量を貯めると、再開した瞬間にゲームのカメラが飛ぶ)。
				_keyboardMouseBridge->EndFrame();
			}
		}

		// ゲームUIの入力配送(キュー放流+ジェスチャ時間前進)。Update 位相より前=クリック等の
		// UI状態変化がゲームロジックから同フレームで見える。時間は UI 時間(止まったフレームは配送しない)。
		if (_uiSystem && gameAdvancing)
		{
			_uiSystem->DispatchInput(_worldContext.IsPlaying()
				? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds);
		}
	}

	void EngineLoop::ConsumePlayViewCommands()
	{
		// 実行側 client の要求(Escape=Stop / F8=Eject)と console(play.eject)の所有者切替を消費する。
		// Stop は policy(PlaySession)へ返す=状態の真実を 1 箇所に保つ。未結線なら機構を直接叩く。
		if (_gameViewportClient)
		{
			switch (_gameViewportClient->TryConsumePendingPlayCommand())
			{
			case GameViewportClient::PendingPlayCommand::Stop:
				if (_onStopRequested) { _onStopRequested(); } else { ExitPlay(); }
				break;
			case GameViewportClient::PendingPlayCommand::Eject:
				RequestPossess(PossessRequest::Eject);
				break;
			default: break;
			}
		}
		if (const PossessRequest request{ TakePossessRequest() }; request != PossessRequest::None)
		{
			PossessGameView(request == PossessRequest::Possess
				|| (request == PossessRequest::Toggle && !_gameViewPossessed));
		}
	}

	void EngineLoop::FollowActiveSceneOnMainViewport()
	{
		if (ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
		{
			// メインビューポートを Active World の描画シーンへ追従させる(play=GameWorld / 編集=EditorWorld)。
			// scene 差し替えは毎フレームのポインタ更新のみ(pipeline/viewstate は viewport ID キーで再利用)。
			// 視点の供給元(client の CameraState)は所有者交代時(PossessGameView)に付け替え済み。
			if (WorldRenderAttachment* activeRender{ _worldContext.Active().Subsystems().Get<WorldRenderAttachment>() })
			{
				mainContext->SetScene(&activeRender->Scene());
			}
		}
	}

	void EngineLoop::PublishViewTimes(const uint64_t renderFrameIndex)
	{
		// Engine のフレーム番号/経過時間を各 ViewportContext へ配る(描画=UiApplication::Tick より前)。
		// 履歴テクスチャのパリティや per-view 定数の frameIndex、マテリアルの Time ノードがこの値を参照する。
		//
		// 同時に **ショーフラグを効かせるか**を決める: エディタの「表示 ▾」は編集中の見え方を弄る道具なので、
		// PIE(GameWorld を描いている viewport)では無視する。判定は play 状態のグローバルではなく
		// **その viewport が GameWorld のシーンを描いているか**で行う — プレビュー/サムネイル窓は play 中も
		// 自分のシーンを描くので、グローバル判定だと巻き込んでしまう。フラグ自体は消さない(Stop で戻る)。
		//
		// **時刻はそのビューが映しているシーンの時計**(Docs/Design/PlayPause.md §7.2): GameWorld のシーンは
		// ゲーム時計の環境時計(デバッグ Pause で止まる・Play 開始時点の時刻から続く)、それ以外(編集用ワールド・
		// プレビュー)は実時間。同じシーンを映すビューは全て同じ時刻になるので、シーン単位の時間の消費者
		// (エフェクト・海)とビュー単位の消費者(雲)が食い違わない。
		// 先にこのフレームで進んだ分を時計へ積む(準備完了の瞬間に止まったフレームは積まない)。
		const WorldGameClock* const clockForRender{ FindActiveGameClock() };
		if (WorldGameClock* const clock{ FindActiveGameClock() })
		{
			clock->EndSimulation();
		}
		NotifyPlayStateIfChanged();
		const RenderScene* playScene{ nullptr };
		if (_worldContext.IsPlaying())
		{
			if (const WorldRenderAttachment* gameRender{
				_worldContext.Game()->Subsystems().Get<WorldRenderAttachment>() })
			{
				playScene = &gameRender->Scene();
			}
		}
		for (ViewportContext& context : _viewports)
		{
			context.SetFrameCount(renderFrameIndex);
			const bool showsGame{ playScene != nullptr && context.Scene() == playScene };
			context.SetTimeSeconds(showsGame && clockForRender != nullptr
				? clockForRender->EnvironmentTimeSeconds() : _timeSeconds);
			context.Settings().applyShowFlags =
				!(playScene != nullptr && context.Scene() == playScene);
		}
	}

	void EngineLoop::TickConsoles()
	{
		// effect.spawn の周回移動(移動する発生源の検証)。
		{
			static double lastEffectTime{ -1.0 };
			TickEffectConsole(lastEffectTime >= 0.0 ? static_cast<float>(std::clamp(_timeSeconds - lastEffectTime, 0.0, 0.1)) : 0.0f);
			lastEffectTime = _timeSeconds;
		}
		TickCameraConsole(_timeSeconds);
	}

	bool EngineLoop::CompleteDeferredFrame(const bool deferConsume)
	{
		if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			_publishedFramePending = true; // モードを切った tick の持ち越しぶんも、ここで片付ける
			CompletePublishedFrame(/*pumpMessages=*/!_pumpedMessagesThisTick);
			_pumpedMessagesThisTick = true;
			_phaseTimer->Begin(FramePhase::Sim);
		}
		else if (deferConsume && !_pumpedMessagesThisTick)
		{
			// 持ち越したフレームを、フレームの途中の窓 / バリアが先に片付けた(その時は OS メッセージを処理していない)。
			(void)UiApplication::GetInstance()->PumpMessages();
			_pumpedMessagesThisTick = true;
		}
		// 今 tick の中で、持ち越したフレームを片付けた(ここ、または途中の窓 / バリア)。
		return _completedPublishedFrameThisTick;
	}

	void EngineLoop::FlushPendingDestroys()
	{
		// **遅延破棄の同期点**(Docs/Design/DeferredDestroy.md): 全位相(FrameBegin/Update/PreRender)で要求された破棄を
		// ここでまとめて実行する。描画へ渡す前 = 破棄済みのものが今フレームに描かれない。観測者の通知(binder の解放・
		// スクリプトの detach・物理の unbind)もここで飛び、破棄が積む変更マークは下の Extract が同フレームで拾う。
		// PostRender で要求された破棄は次フレームのこの点で実行される。
		// 破棄通知による binding の解放は描画シーンへの書き込みなので、同期点の窓(RenderSceneWriteGate の SyncWindow)を開く。
		{
			const RenderSceneSyncWindowScope destroySyncWindow{};
			_worldContext.Editor().FlushPendingDestroys();
			if (World* gameWorld{ _worldContext.Game() })
			{
				gameWorld->FlushPendingDestroys();
			}
			// プレビュー・サムネイルなど、ほかの World も同じ点で(持ち主は自分で flush しない)。
			for (WorldRenderAttachment* const attachment : WorldRenderAttachment::Live())
			{
				World& world{ attachment->AttachedWorld() };
				if (&world != &_worldContext.Editor() && &world != _worldContext.Game())
				{
					world.FlushPendingDestroys();
				}
			}
		}
	}

	void EngineLoop::VisualizeActiveWorld()
	{
		// コンポーネント可視化(viz.Mode / viz.<型>): 登録済み visualizer がこの world の描画シーンのキューへ発行する
		// (World::DebugDrawSink = そのシーンのビューにだけ出る。プレビュー等の他シーンへは漏れない)。
		// 描画フラッシュ(UiApplication::Tick)より前・one-shot なので毎フレームここで積み直す。
		{
			WorldRenderAttachment* activeRender{
				_worldContext.Active().Subsystems().Get<WorldRenderAttachment>() };
			// 表示中の分類 = この world を描くビューのショーフラグの和(どのビューでも隠れている分類は発行しない)。
			ComponentVisualizeContext vizContext{ .shownCategories = 0u, .playWorld = _worldContext.IsPlaying() };
			for (const ViewportContext& context : _viewports)
			{
				if (activeRender == nullptr || context.Scene() != &activeRender->Scene())
				{
					continue;
				}
				for (uint32_t category{ 0 }; category < kDebugDrawCategoryCount; ++category)
				{
					const ShowFlags flag{ ShowFlagForDebugCategory(static_cast<DebugDrawCategory>(category)) };
					if (flag == ShowFlags::None || context.Settings().IsShown(flag))
					{
						vizContext.shownCategories |= DebugDrawCategoryBit(static_cast<DebugDrawCategory>(category));
					}
				}
			}
			WorldDebugVisualizer::Get().VisualizeWorld(_worldContext.Active(), vizContext);
		}
	}

	void EngineLoop::UpdateGizmo()
	{
		// ギズモの画面一定サイズ/ピック閾値をモニタDPIへ追従させる(ウィンドウを知るのはここ)。
		if (_mainWindow)
		{
			if (PlatformBaseWindow* platformWindow{ _mainWindow->GetPlatformWindow() })
			{
				TransformGizmo::Get().SetDpiScale(platformWindow->GetDpiScale());
			}
		}
		// ギズモの担当 view = キーボードフォーカスのペイン(グローバル単一状態のため、分割時は
		// フォーカスペインだけが Update/描画/ピックする。単面時はメイン=従来と同値)。
		//
		// ホバー/ドラッグの解決(Update)は入力処理なので**ゲーム側のここ**で行い、見た目だけを描画入力として
		// 公開する(GizmoPass は公開済みの GizmoDrawState を読むだけ = 描画パスがギズモ本体を読み書きしない)。
		// 視点は担当 view の今のカメラ(全位相の更新の後 = この後の Extract が描画へ渡すのと同じ値)。
		{
			const ViewportId focusedViewport{ _clientList.Focus() };
			TransformGizmo& gizmo{ TransformGizmo::Get() };
			gizmo.SetActiveViewId(focusedViewport == ViewportId::invalid() ? 0 : focusedViewport.raw);
			const ViewportId gizmoViewport{ focusedViewport == ViewportId::invalid() ? _mainViewportId : focusedViewport };
			if (const ViewportContext* gizmoContext{ _viewports.get(gizmoViewport) })
			{
				const CameraState* const camera{ gizmoContext->Camera() };
				const uint32_t width{ gizmoContext->GetViewport().Width() };
				const uint32_t height{ gizmoContext->GetViewport().Height() };
				if (camera != nullptr && width > 0 && height > 0)
				{
					const RenderView gizmoView{ BuildRenderView(*camera, width, height) };
					gizmo.Update(TransformGizmo::MakeFrameView(gizmoView));
				}
			}
			gizmo.PublishDrawState();
		}
	}

	void EngineLoop::UpdateGameUi(const float deltaSeconds)
	{
		// ゲームUI: binding flush → layout → (dirty時のみ)paint。PreRender 後=ゲーム/エディタの
		// UiState::Set が全て済んだ後、描画発行(UiApplication::Tick)の直前に UI 状態を確定する。
		if (_uiSystem && _mainWindow)
		{
			uint32_t uiWidth{ 0 };
			uint32_t uiHeight{ 0 };
			float uiDpiScale{ 1.0f };
			if (PlatformBaseWindow* platformWindow{ _mainWindow->GetPlatformWindow() })
			{
				platformWindow->GetClientSize(uiWidth, uiHeight);
				uiDpiScale = platformWindow->GetDpiScale();
			}
			// ゲーム UI のアニメは UI 時間(デバッグ Pause で止まる。レイアウトは止まっていても毎フレーム行う)。
			_uiSystem->Update(_worldContext.IsPlaying() ? UiDeltaSeconds(*_worldContext.Game(), deltaSeconds) : deltaSeconds,
				uiWidth, uiHeight, uiDpiScale);
			// GameUi パスはレイアウト・入力と同一のコンテンツスケールで論理px→物理pxへ射影する。
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetGameUiContentScale(_uiSystem->GetContentScale());
			}
		}
	}

	void EngineLoop::PublishViewportDrawItems()
	{
		// viewport 合成矩形(draw item)の発行。**矩形の真実は UI layout(UiViewportSlot の arrange 結果)**で、
		// ここは論理px→backbuffer 物理px 変換(contentScale)と ViewportId 復元だけを行う(発行側=DPI 変換の
		// 責務)。コンポジタと入力配送(hit-test)へ**同じリスト**を配る。
		{
			ViewportDrawItem items[8]{};
			size_t itemCount{ 0 };
			if (_uiSystem)
			{
				const float scale{ _uiSystem->GetContentScale() };
				for (const ui::UiViewportSlotItem& slot : _uiSystem->GetViewportSlots())
				{
					if (itemCount >= std::size(items))
					{
						break;
					}
					// 縁を丸めてから 幅=右-左 で確定する(隣接スロット間にギャップ/重なりを作らない)。
					const int32_t left{ static_cast<int32_t>(std::lround(slot.rect.Left() * scale)) };
					const int32_t top{ static_cast<int32_t>(std::lround(slot.rect.Top() * scale)) };
					const int32_t right{ static_cast<int32_t>(std::lround(slot.rect.Right() * scale)) };
					const int32_t bottom{ static_cast<int32_t>(std::lround(slot.rect.Bottom() * scale)) };
					if (right <= left || bottom <= top)
					{
						continue;
					}
					// リスト順=合成順(スロットは paint 走査順で届く)。
					items[itemCount++] = ViewportDrawItem{ ViewportId{ slot.viewportId }, left, top,
						static_cast<uint32_t>(right - left), static_cast<uint32_t>(bottom - top) };
				}
			}
			// スロットが 1 枚も無ければ何も合成しない(シーンレイヤーは UI ツリーの真実。ゲームUI/デバッグは
			// 別レイヤーなので、HUD の差し替えでスロットが消えることはない)。
			const Span<const ViewportDrawItem> itemSpan{ items, itemCount };
			if (UiRenderer* renderer{ UiApplication::GetInstance()->GetRenderer() })
			{
				renderer->SetViewportDrawItems(*_mainWindow, itemSpan); // draw item はウィンドウ単位
			}
			_clientList.SetDrawItems(itemSpan);
		}
	}

	void EngineLoop::CloseOrCarryFrame(const bool deferConsume)
	{
		// 描画フレームは通常、描画側(UiRenderer::EndFrame)が閉じている。描画を 1 度も発行しなかった tick
		// (終了要求で UiApplication::Tick が早期 return した等)だけ、開きっぱなしにしないようここで閉じる。
		// 検証モードでは閉じない・退役させない(公開したパケットと開いた描画フレームを次の tick へ持ち越す)。
		if (!deferConsume)
		{
			// 描画側が閉じていない = このフレームは描いていない。描画側で適用する変更(フォントアトラス)が未適用のまま残るので、
			// 退役ではなく「描かずに捨てる」にする(起きるのは終了要求の tick だけ = 描画側の状態ごと捨てる)。
			const bool notDrawn{ _renderSystem && _renderSystem->IsInRenderFrame() };
			if (notDrawn)
			{
				_renderSystem->EndRenderFrame();
			}
			RetireFramePacket(/*discard=*/notDrawn); // 描画フレームは閉じている = 描画はもうパケットを読まない
		}
		else if (_frameHandoff && _frameHandoff->Published() != nullptr)
		{
			// 公開済みのフレームを次の tick へ持ち越す。以後、同期点の窓 / バリアへ入る経路は、先にこのフレームを片付ける
			// (RenderSceneWriteGate の待ち。次の tick の同期点の頭より前に、プレビューの flush や寿命操作が来てもよい)。
			_publishedFramePending = true;
			RenderSceneWriteGate::SetRenderChainWaiter(
				[](void* const user) { static_cast<EngineLoop*>(user)->CompletePublishedFrame(/*pumpMessages=*/false); }, this);
		}
	}

	void EngineLoop::EndFrameStats()
	{
		_phaseTimer->EndFrame(GCVarStatsFramePhases.Get());
		// 描画の CPU 内訳(stats.RenderPhases。Render 位相の中身。Docs/Design/RenderPhaseStats.md)も同じフレーム境界で締める。
		// 描画の連鎖が走っている間は触らない(FinishRenderChainFrame が、連鎖が止まった所で締める)。
		if (!_renderChainKicked)
		{
			RenderPhaseStats::EndFrame();
		}
		ReportOutOfWindowSceneWrites(_frameCount);
	}

	TaskSystem& EngineLoop::GetTaskSystem()
	{
		ZEN_ASSERT_MSG(_taskSystem != nullptr, u8"PreInit 前に GetTaskSystem が呼ばれた");
		return *_taskSystem;
	}

	ResourceManager& EngineLoop::GetResourceManager()
	{
		ZEN_ASSERT_MSG(_resourceManager != nullptr, u8"PreInit 前に GetResourceManager が呼ばれた");
		return *_resourceManager;
	}


	RenderSystem& EngineLoop::GetRenderSystem()
	{
		ZEN_ASSERT_MSG(_renderSystem != nullptr, u8"PreInit 前に GetRenderSystem が呼ばれた");
		return *_renderSystem;
	}

	IViewportClient& EngineLoop::GetViewportClient()
	{
		ZEN_ASSERT_MSG(_viewportClient != nullptr, u8"viewport client 未注入で GetViewportClient が呼ばれた");
		return *_viewportClient;
	}

	bool EngineLoop::IsExitRequested() const
	{
		return _exitRequested || (UiApplication::GetInstance() && UiApplication::GetInstance()->IsExitRequested());
	}
}
