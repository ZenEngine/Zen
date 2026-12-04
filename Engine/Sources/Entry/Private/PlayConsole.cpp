#include "EngineConsole.h"
#include "EngineLoopLog.h"
#include <ZnCore/Console/Console.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/StringParse.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <cstdint>

namespace zen
{
	namespace
	{
		enum class PauseCommand : uint8_t { None, Pause, Resume, Toggle };

		// コマンドが受け付けた要求。実行は EngineLoop::Tick が決まった位置で行う(コマンドの実行中に client の差し替えや破棄を始めない)。
		struct PlayRequests final
		{
			PossessRequest possess{ PossessRequest::None };
			bool quit{ false };
			PauseCommand pause{ PauseCommand::None };
			uint32_t steps{ 0 };
			// 編集中に受けた Pause 要求(game.reset = 「Pause 予約 → Play」)。次の Play の最初のフレーム先頭で時計へ写す
			// (Play 中の play.pause と違い、edit 中の要求を捨てない。GameVerificationLoop.md §2.2)。
			bool pauseOnNextPlay{ false };
			// Step 幅の設定は Play をまたいで保つ(Play ごとに作り直す時計へ毎フレーム写す)。
			WorldGameClock::StepMode stepMode{ WorldGameClock::StepMode::FixedStep };
		};
		PlayRequests g_requests{};

		// app.quit — 次のフレーム先頭でループを終了する(自動化/エージェント用。--exit-frame の対話版)。
		// 受け付けだけ行い、EngineLoop::Tick が消費して _exitRequested を立てる(コマンド実行中に破棄を始めない)。
		zen::ConsoleCommand g_cmdAppQuit{
			u8"app.quit",
			u8"ランタイムを終了する(次フレームで停止。console.exec / --exec-at から呼べる)",
			[](Span<const StringView>)
			{
				g_requests.quit = true;
				ZEN_LOG(LogEngineLoop, Info, u8"[app.quit] 終了を要求しました");
			}
		};

		// play.eject [0|1] — 実行中にメインビューポートの所有者を切り替える。1=eject(編集側の自由カメラ+
		// 編集操作へ返す。実行は続く)、0=possess(実行側=ゲームカメラ+ゲーム入力へ戻す)。省略でトグル。
		zen::ConsoleCommand g_cmdPlayEject{
			u8"play.eject",
			u8"実行中の視点/入力を編集側(1)⇄実行側(0)で切り替える。 play.eject [0|1](省略でトグル)",
			[](Span<const StringView> args)
			{
				g_requests.possess = args.size() >= 1
					? (ParseFloatOr(args[0], 1.0f) != 0.0f ? PossessRequest::Eject : PossessRequest::Possess)
					: PossessRequest::Toggle;
			}
		};

		// ---- デバッグ用 Pause/Step(Docs/Design/PlayPause.md §10)。受け付けだけ行い、反映は次のフレーム先頭
		//      (EngineLoop::Tick の ApplyPauseCommands = 時計の BeginFrame の直前)。Play 中の GameWorld にだけ効く。 ----
		zen::ConsoleCommand g_cmdPlayPause{
			u8"play.pause",
			u8"実行中のゲームを一時停止する(デバッグ用。準備中なら準備完了で止まる予約になる)",
			[](Span<const StringView>) { g_requests.pause = PauseCommand::Pause; }
		};
		zen::ConsoleCommand g_cmdPlayResume{
			u8"play.resume",
			u8"一時停止を解除する",
			[](Span<const StringView>) { g_requests.pause = PauseCommand::Resume; }
		};
		zen::ConsoleCommand g_cmdPlayTogglePause{
			u8"play.togglepause",
			u8"一時停止/解除を切り替える(Pause キー)",
			[](Span<const StringView>) { g_requests.pause = PauseCommand::Toggle; }
		};
		// play.step [n] — n フレーム進める(1 フレームに 1 つずつ消費)。Pause していなければ Pause してから進める。
		zen::ConsoleCommand g_cmdPlayStep{
			u8"play.step",
			u8"一時停止中のゲームを n フレーム進める(既定 1)。 play.step [n]",
			[](Span<const StringView> args)
			{
				const float count{ args.size() >= 1 ? ParseFloatOr(args[0], 1.0f) : 1.0f };
				g_requests.steps += count >= 1.0f ? static_cast<uint32_t>(count) : 1u;
			}
		};
		// play.stepmode fixed|last — Step 幅: 物理の固定刻み(既定)/ 最後の通常実行フレームの dt(PlayPause.md §8)。
		zen::ConsoleCommand g_cmdPlayStepMode{
			u8"play.stepmode",
			u8"Step 幅を切り替える。 play.stepmode fixed|last(fixed = 物理の固定刻み / last = 最後の通常実行フレームの dt)",
			[](Span<const StringView> args)
			{
				if (args.empty())
				{
					ZEN_LOG(LogEngineLoop, Warning, u8"[play.stepmode] 引数が必要です: fixed | last");
					return;
				}
				g_requests.stepMode = args[0] == StringView{ u8"last" }
					? WorldGameClock::StepMode::LastNormalDelta : WorldGameClock::StepMode::FixedStep;
				ZEN_LOG(LogEngineLoop, Info, u8"[play.stepmode] {Mode}",
					g_requests.stepMode == WorldGameClock::StepMode::LastNormalDelta ? u8"last" : u8"fixed");
			}
		};
	}

	void RequestPossess(const PossessRequest request)
	{
		g_requests.possess = request;
	}

	PossessRequest TakePossessRequest()
	{
		const PossessRequest request{ g_requests.possess };
		g_requests.possess = PossessRequest::None;
		return request;
	}

	bool IsAppQuitRequested()
	{
		return g_requests.quit;
	}

	void RequestGamePause(const bool playing)
	{
		if (playing)
		{
			g_requests.pause = PauseCommand::Pause;
		}
		else
		{
			g_requests.pauseOnNextPlay = true;
		}
	}

	void RequestGameResume()
	{
		g_requests.pause = PauseCommand::Resume;
	}

	void RequestGameSteps(const uint32_t count)
	{
		g_requests.steps += count;
	}

	void ApplyGamePauseRequests(WorldGameClock* const clock)
	{
		if (clock == nullptr)
		{
			// Play 中だけ効く(edit 中の要求は捨てる = 次の Play が勝手に止まらない)。
			g_requests.pause = PauseCommand::None;
			g_requests.steps = 0;
			return;
		}
		clock->SetStepMode(g_requests.stepMode);
		if (g_requests.pauseOnNextPlay)
		{
			g_requests.pauseOnNextPlay = false;
			clock->SetPauseRequested(true); // 門が閉じていれば予約、開いていれば実効(PlayPause.md §5)
		}
		switch (g_requests.pause)
		{
		case PauseCommand::Pause: clock->SetPauseRequested(true); break;
		case PauseCommand::Resume: clock->SetPauseRequested(false); break;
		case PauseCommand::Toggle: clock->SetPauseRequested(!clock->IsPauseRequested()); break;
		case PauseCommand::None: break;
		}
		g_requests.pause = PauseCommand::None;
		if (g_requests.steps > 0)
		{
			clock->RequestSteps(g_requests.steps);
			g_requests.steps = 0;
		}
	}
}
