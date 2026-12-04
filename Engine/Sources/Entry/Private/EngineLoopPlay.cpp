#include <ZnEntry/EngineLoop.h>
#include "EngineLoopLog.h"
#include "EngineConsole.h"
#include <ZnCore/Logging/Log.h>
#include <ZnEngine/Camera/WorldCameraAttachment.h>
#include <ZnEngine/Entity/PlayWorldSetup.h>
#include <ZnEngine/GameViewportClient.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnInput/PlayerInput.h>
#include <ZnInput/PlayerInputRegistry.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>
#include <ZnRenderer/RenderSceneWriteGate.h>
#include <ZnScripting/ScriptHost.h>
#include <chrono>
#include <vector>

namespace zen
{
	namespace
	{
		// 未指定の seed を実時間から決める(0 にならないよう最下位ビットを立てる。Docs/Design/GameVerificationLoop.md §6.2)。
		[[nodiscard]] uint64_t DeriveSeedFromClock()
		{
			// presubmit-allow(cpp-no-std-clock): 経過時間の計測ではなく、実時間(壁時計)から seed を作る
			const auto now{ std::chrono::system_clock::now().time_since_epoch() };
			return static_cast<uint64_t>(std::chrono::duration_cast<std::chrono::nanoseconds>(now).count()) | 1u;
		}
	}

	void EngineLoop::EnterPlay()
	{
		if (_worldContext.IsPlaying())
		{
			return;
		}
		// GameWorld の描画の添付(RenderScene・GPU 資源)を作る = 描画側の所有物の寿命操作。sim と描画を重ねるモードでは、
		// 描画の連鎖が手持ちのフレームを処理し終えてから行う(バリアが待つ)。
		const RenderSceneBarrierScope lifetimeBarrier{};
		// EditorWorld を複製して GameWorld を作る(play が編集世界を汚さない)。以後 WorldContext.Active() は
		// GameWorld を返し、Tick の描画/カメラ/skinned は自動でそちらを見る。
		World& gameWorld{ _worldContext.CreateGameWorld() };
		// 起動順は PopulatePlayWorld が真実: サブシステム(登録+初期化)→ 複製。複製時の NotifyEntityReady が
		// 物理/アニメ/入力の添付へ届く(逆順だと結線されず「絵は出るが動かない」になる=2026-09-14 の実害)。
		// EditorWorld と同じ標準セット(sink は挟まない=scripts は下の interop 移送が担い、以後の変化の購読は ScriptHost::EnterPlay が付ける)。
		// dev の既定マテリアルは EditorWorld PreInit が global ResourceManager(固定 Guid)へ作成済み
		// なので GameWorld で再作成しない(同一 Guid 二重 AddProcedural を避ける)。
		std::vector<ComponentHandleRemap> componentRemap{}; // コンポーネント個体の対応(スクリプトの個体 / 値の中のコンポーネント参照の写像)
		const std::vector<EntityHandleRemap> remap{ PopulatePlayWorld(gameWorld, _worldContext.Editor(),
			[this](World& world)
			{
				RegisterWorldSubsystems(world);
				// ゲーム時計は GameWorld だけが持つ(EditorWorld は実時間。Docs/Design/GameTime.md §1)。
				world.Subsystems().Register<WorldGameClock>();
				InitializeWorldSubsystems(world);
				if (WorldGameClock* const clock{ FindGameClock(world) })
				{
					// Step 幅の正本 = 物理の固定刻み。時刻の基準 = 今の編集用ワールドの時刻(描画の時刻が巻き戻らない)。
					if (const WorldPhysicsAttachment* const physics{ world.Subsystems().Get<WorldPhysicsAttachment>() })
					{
						clock->SetFixedStep(physics->GetSettings().fixedDeltaSeconds, physics->GetSettings().maxStepsPerFrame);
					}
					clock->SetStartTime(_timeSeconds);
				}
			}, &componentRemap) };
		// 起動構成(Experience / GameRules の既定)は Entity ではないので複製に乗らない。ここで写す(C# の GameSession が
		// Play 開始時に game world から読む。Docs/Design/GameFramework.md §3)。
		if (const WorldGameSettings* const from{ _worldContext.Editor().Subsystems().Get<WorldGameSettings>() })
		{
			if (WorldGameSettings* const to{ gameWorld.Subsystems().Get<WorldGameSettings>() })
			{
				to->CopyFrom(*from);
				if (to->seed == 0)
				{
					// 未指定なら実時間から決める(毎回違う)。再現したいときはログの値を --seed / game.reset に渡す。
					to->seed = DeriveSeedFromClock();
				}
				ZEN_LOG(LogEngineLoop, Info, u8"[play] seed = {Seed}(起動構成: 衝突プリセット {Presets} 件)", to->seed, to->collisionPresets.size());
			}
		}
		gameWorld.Subsystems().BeginPlay();
		// スクリプト(item 2): editor world のインスタンスを複製の game world へ移送する(remap で写像)。
		// subsystems 起動後に呼ぶ=移送インスタンスの OnAttach が transform 等を正しく読める。
		if (_scriptHost)
		{
			_scriptHost->EnterPlay(gameWorld, remap, componentRemap);
		}
		// メインビューポートの所有者を実行側 client へ交代する(視点=GameWorld の CameraDirector の確定 Frame、
		// 入力=全消費。編集側 client は配送対象から外れ、ピック/削除/自由カメラ/パッドが実行中に動かない)。
		if (!_gameViewportClient)
		{
			_gameViewportClient = std::make_unique<GameViewportClient>();
			_gameViewportClient->SetViewport(_mainViewportId);
			if (input::PlayerInput* mainPlayer{ GetPlayerInput(0) })
			{
				_gameViewportClient->BindInput(mainPlayer->System());
			}
		}
		_gameViewportClient->SetWorld(&gameWorld);
		if (_viewportClient)
		{
			// CameraComponent が無いレベルでも編集時の視点から続けて見える(カメラが現れ次第そちらへ)。
			_gameViewportClient->SetFallbackCamera(_viewportClient->Camera());
		}
		ConsoleTargets().gameViewportClient = _gameViewportClient.get(); // camera.target/camera.cut の対象
		ConsoleTargets().gameWorld = &gameWorld;
		PossessGameView(true);
		ZEN_LOG(LogEngineLoop, Info, u8"[play] GameWorld を生成して実行モードへ遷移");
	}

	void EngineLoop::RequestPause()
	{
		RequestGamePause(_worldContext.IsPlaying());
	}

	void EngineLoop::RequestResume()
	{
		RequestGameResume();
	}

	void EngineLoop::RequestSteps(const uint32_t count)
	{
		RequestGameSteps(count);
	}

	WorldGameClock* EngineLoop::FindActiveGameClock()
	{
		return _worldContext.IsPlaying() ? FindGameClock(*_worldContext.Game()) : nullptr;
	}

	void EngineLoop::NotifyPlayStateIfChanged()
	{
		PlayStateInfo state{};
		if (const WorldGameClock* const clock{
			_worldContext.IsPlaying() ? FindGameClock(*_worldContext.Game()) : nullptr })
		{
			state.playing = true;
			state.pauseRequested = clock->IsPauseRequested();
			state.pauseEffective = clock->IsPauseEffective();
		}
		else
		{
			state.playing = _worldContext.IsPlaying();
		}
		if (state == _lastPlayState)
		{
			return;
		}
		_lastPlayState = state;
		ZEN_LOG(LogEngineLoop, Info, u8"[play] 状態: playing={Playing} pause={Pause}{Reserved}",
			static_cast<int32_t>(state.playing), static_cast<int32_t>(state.pauseEffective),
			(state.pauseRequested && !state.pauseEffective) ? u8"(予約中)" : u8"");
		if (_onPlayStateChanged)
		{
			_onPlayStateChanged(state);
		}
	}

	void EngineLoop::ExitPlay()
	{
		if (!_worldContext.IsPlaying())
		{
			return;
		}
		// GameWorld と、その描画の添付を壊す = 描画側の所有物の寿命操作(EnterPlay と同じ。バリアが描画の完了を待つ)。
		const RenderSceneBarrierScope lifetimeBarrier{};
		// スクリプト(item 2): game world がまだ生きているうちに editor world へ巻き戻す
		// (game インスタンス破棄 → active world を editor へ戻し editor インスタンスを復元)。
		if (_scriptHost)
		{
			_scriptHost->ExitPlay();
		}
		// 所有者を編集側へ戻し、実行側 client から GameWorld の参照を外す(World 破棄より前)。
		PossessGameView(false);
		ConsoleTargets().gameViewportClient = nullptr;
		ConsoleTargets().gameWorld = nullptr;
		if (_gameViewportClient)
		{
			_gameViewportClient->SetWorld(nullptr);
		}
		if (World* gameWorld{ _worldContext.Game() })
		{
			gameWorld->Subsystems().EndPlay();
			gameWorld->Subsystems().Deinitialize(); // render/physics/anim を逆順破棄(device より先=ここで安全)
		}
		_worldContext.DestroyGameWorld(); // Active は EditorWorld へ戻る
		ZEN_LOG(LogEngineLoop, Info, u8"[stop] GameWorld を破棄して編集モードへ遷移");
	}

	void EngineLoop::PossessGameView(const bool possess)
	{
		if (possess == _gameViewPossessed)
		{
			return;
		}
		if (possess && (!_gameViewportClient || !_worldContext.IsPlaying()))
		{
			ZEN_LOG(LogEngineLoop, Warning, u8"[play.eject] 実行モードではないため possess できません");
			return;
		}
		IViewportClient* const from{ possess ? _viewportClient.get() : static_cast<IViewportClient*>(_gameViewportClient.get()) };
		IViewportClient* const to{ possess ? static_cast<IViewportClient*>(_gameViewportClient.get()) : _viewportClient.get() };
		// 外れる側を先に非アクティブ化(押下状態/マッピングコンテキストを落とす)→ リストで同じ位置に交代 →
		// 入る側をアクティブ化して、メインビューポートの視点供給元を入る側の CameraState へ向ける。
		if (from)
		{
			from->SetInputActive(false);
		}
		_clientList.Replace(from, to);
		_clientList.SetFocus(_mainViewportId);
		if (to)
		{
			to->SetInputActive(true);
			if (ViewportContext* mainContext{ _viewports.get(_mainViewportId) })
			{
				mainContext->SetViewClient(to); // 視点を答える client の付け替え(視点もカメラカットの番号もこの client に聞く)
				// 出力の視点供給元の付け替え=不連続(自由カメラ⇄ゲームカメラは飛ぶ)。番号の一致に関係なく履歴を切る。
				mainContext->InvalidateTemporalHistory();
			}
		}
		// ゲーム側のマッピングコンテキスト(Input.json の activeByDefault)は実行側が所有者の間だけ積む。
		// 降ろすときは C# が名前で積んだ状態依存のものも含めて全部降ろす(編集側へ漏らさない)。
		// メインビューポート=プレイヤー 0。追加ペインをプレイヤー化したときは、そのペインの所有者交代で
		// 対応する番号を積み降ろしする。
		if (input::PlayerInput* mainPlayer{ GetPlayerInput(0) })
		{
			if (possess) { mainPlayer->Mappings().ActivateDefaults(); } else { mainPlayer->Mappings().DeactivateAll(); }
		}
		_gameViewPossessed = possess;
		ZEN_LOG(LogEngineLoop, Info, u8"[play] メインビューポートの所有者: {Owner}",
			possess ? u8"実行側(ゲームカメラ+ゲーム入力)" : u8"編集側(自由カメラ+編集操作)");
	}

	input::PlayerInput* EngineLoop::GetPlayerInput(const int32_t index) noexcept
	{
		return _playerInputs ? _playerInputs->Get(index) : nullptr;
	}

	int32_t EngineLoop::GetPlayerInputCount() const noexcept
	{
		return _playerInputs ? _playerInputs->Count() : 0;
	}

	int32_t EngineLoop::AddPlayerInput(const input::PlayerInputDesc& desc)
	{
		return _playerInputs ? _playerInputs->Add(desc) : -1;
	}
}
