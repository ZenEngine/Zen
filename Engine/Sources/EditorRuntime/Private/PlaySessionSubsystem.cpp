#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h> // StringView

namespace zen
{
	namespace
	{
		ZEN_DEFINE_LOG_CATEGORY_STATIC(LogPlaySession, Info, All);

		// play/stop の要求受け(console。適用は FrameBegin tick=描画中にサブシステムを触らない pending パターン。
		// プロセス単一の play セッションなので file-scope でよい)。standalone(EditorRuntime 未リンク)では
		// これらは登録されない=常時 play の運用に委ねる。
		bool g_playPending{ false };
		bool g_playTarget{ false };

		zen::ConsoleCommand g_cmdPlay{
			u8"play",
			u8"実行モード(play)へ遷移する(対象 World の per-world サブシステムへ BeginPlay + スクリプト play)",
			[](Span<const StringView>) { g_playTarget = true; g_playPending = true; }
		};

		zen::ConsoleCommand g_cmdStop{
			u8"stop",
			u8"編集モード(edit)へ戻る(EndPlay + スクリプト stop)",
			[](Span<const StringView>) { g_playTarget = false; g_playPending = true; }
		};
	}

	PlaySessionSubsystem::PlaySessionSubsystem(EditorEngine& editor, TickScheduler& tickScheduler)
		: EditorSubsystem{ editor }
		, _tickScheduler{ tickScheduler }
	{
	}

	PlaySessionSubsystem::~PlaySessionSubsystem() = default;

	void PlaySessionSubsystem::SetPlayHandlers(InplaceFunction<void()> onEnterPlay, InplaceFunction<void()> onExitPlay)
	{
		_onEnterPlay = std::move(onEnterPlay);
		_onExitPlay = std::move(onExitPlay);
	}

	void PlaySessionSubsystem::DeclareDependencies(EditorSubsystemDependencyBuilder& builder) const
	{
		builder.Optional<SceneSyncSubsystem>(); // Play の開始はシーンの受信完了を待つ(GameFramework.md §4 の 0)
	}

	void PlaySessionSubsystem::Initialize(EditorSubsystemCollection& collection)
	{
		_sceneSync = collection.Get<SceneSyncSubsystem>();
		_applyTick.BindLambda([this](const TickInfo&) { ApplyPending(); });
		_applyTick.SetGroup(TickGroup::FrameBegin);
		_applyTick.SetDebugName(u8"PlaySession.Apply");
		_tickScheduler.Register(_applyTick);
	}

	void PlaySessionSubsystem::Deinitialize()
	{
		_tickScheduler.Unregister(_applyTick);
		if (_playing)
		{
			SetPlaying(false); // shutdown 時は edit へ戻す(BeginPlay 後始末=EndPlay 対称)
		}
	}

	void PlaySessionSubsystem::RequestPlay()
	{
		g_playTarget = true;
		g_playPending = true;
	}

	void PlaySessionSubsystem::RequestStop()
	{
		g_playTarget = false;
		g_playPending = true;
	}

	void PlaySessionSubsystem::ApplyPending()
	{
		if (!g_playPending)
		{
			return;
		}
		// Play は、エディタからのシーン(Entity と起動構成)を受け終えてから始める。先に `play` が届いたら保留する
		// (接続直後はスナップショットの送信より `play` が先に着き得る。起動構成が未着のまま始めると「未指定」と区別できない)。
		if (g_playTarget && _sceneSync != nullptr && !_sceneSync->IsReadyForPlay())
		{
			if (!_loggedWaiting)
			{
				_loggedWaiting = true;
				ZEN_LOG(LogPlaySession, Info, u8"Play: エディタからのシーンの受信を待っています");
			}
			return;
		}
		_loggedWaiting = false;
		g_playPending = false;
		SetPlaying(g_playTarget);
	}

	void PlaySessionSubsystem::SetPlaying(const bool play)
	{
		if (_playing == play)
		{
			return;
		}
		_playing = play;
		// 機構(GameWorld 生成/複製/破棄 + BeginPlay/EndPlay + Active/カメラ切替)は EngineLoop 側。
		// ここ(policy)は Launcher が結線したハンドラを叩くだけ(逆依存を作らない)。
		if (play)
		{
			if (_onEnterPlay)
			{
				_onEnterPlay();
			}
		}
		else
		{
			if (_onExitPlay)
			{
				_onExitPlay();
			}
		}
	}
}
