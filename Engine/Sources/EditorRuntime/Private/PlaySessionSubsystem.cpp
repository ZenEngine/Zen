#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/SceneSyncSubsystem.h>

#include <ZnCore/Console/Console.h>
#include <ZnCore/Logging/Log.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h> // StringView
#include <ZnEngine/Assets/ResourceManager.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Entity/WorldAssetClosure.h>
#include <ZnPhysicsIntegration/WorldPhysicsAttachment.h>

#include <string>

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

		// Play 前の閉包の待ちの上限(Docs/Design/PlayPathUnificationPlan.md D2)。超えたら Play を始めない(Failed)。
		// 初回の cook(マテリアルのコンパイル等)はエディタがレベルを開いた時点から背景で進むので、通常は Play までに揃っている。
		CVarFloat GCVarReadyTimeoutSeconds{ u8"play.ReadyTimeoutSeconds", 120.0f,
			u8"Play 前に資産の閉包と物理の結線が揃うのを待つ上限(秒)。超えたら Play を始めず理由(未到着の資産)を Error で出す" };

		[[nodiscard]] String ToString(const uint64_t value)
		{
			const std::string text{ std::to_string(value) };
			return String{ StringView{ reinterpret_cast<const char8_t*>(text.data()), text.size() } };
		}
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

	void PlaySessionSubsystem::SetReadinessSources(InplaceFunction<World*()> editorWorld, ResourceManager* resources)
	{
		_editorWorld = std::move(editorWorld);
		_resources = resources;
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
			_startState = PlayStartState::WaitingForScene;
			return;
		}
		_loggedWaiting = false;
		// Play は、編集中の World が参照する資産の閉包と物理の結線が揃ってから始める(D2。UE / Unity の「Hard 参照は
		// ロード済みで BeginPlay」と同じ保証 = 床抜け・当たり無しの時間を作らない)。
		if (g_playTarget && !_playing && !PollReadiness())
		{
			return;
		}
		ResetReadinessWait();
		if (!g_playTarget && !_playing)
		{
			_startState = PlayStartState::Idle; // 待ちの間に Stop された
		}
		g_playPending = false;
		SetPlaying(g_playTarget);
	}

	void PlaySessionSubsystem::ResetReadinessWait()
	{
		_waiting = false;
		_waitRoots.clear();
		_lastLoggedPending = 0xFFFFFFFFu;
	}

	bool PlaySessionSubsystem::PollReadiness()
	{
		World* const world{ _editorWorld ? _editorWorld() : nullptr };
		if (world == nullptr || _resources == nullptr)
		{
			return true; // 待つ物の出どころが無い(テスト・合成ルートの未結線)
		}
		const bool first{ !_waiting };
		if (first)
		{
			_waiting = true;
			_waitStart = PlatformInstant::Now();
			_startFailure.clear();
			_waitRoots.clear();
			CollectWorldAssetRoots(*world, _waitRoots);
		}
		// エディタ接続中は資産の場所が cook-on-resolve で後から届く = 「場所の未着」も待つ。スタンドアロンは来ないので待たない。
		const bool waitForRegistration{ _sceneSync != nullptr && _sceneSync->ReceivesSceneFromEditor() };
		const WorldAssetReadiness assets{ EvaluateAssetReadiness(*_resources,
			Span<const ResourceId>{ _waitRoots.data(), _waitRoots.size() }, first, waitForRegistration) };
		const WorldPhysicsAttachment* const physics{ world->Subsystems().Get<WorldPhysicsAttachment>() };
		// 読めなかった資産を参照する結線は待っても解けない = 失敗があるときは物理の待ちを数えない(資産の Warning で残す)。
		const size_t pendingBindings{ physics != nullptr && assets.failed.empty() ? physics->PendingBindingCount() : 0 };
		const double elapsed{ _waitStart.ElapsedAsSeconds() };
		if (assets.IsSettled() && pendingBindings == 0)
		{
			if (!assets.failed.empty())
			{
				ZEN_LOG(LogPlaySession, Warning, u8"Play: 読めなかった資産が {Count} 件あります(待たずに始めます): {Assets}",
					static_cast<uint64_t>(assets.failed.size()),
					DescribeAssets(*_resources, Span<const ResourceId>{ assets.failed.data(), assets.failed.size() }).GetData());
			}
			if (_lastLoggedPending != 0xFFFFFFFFu)
			{
				ZEN_LOG(LogPlaySession, Info, u8"Play: 資産の閉包と物理の結線が揃いました({Seconds} 秒。資産 {Count} 件)",
					elapsed, static_cast<uint64_t>(assets.total));
			}
			_startState = PlayStartState::Playing;
			return true;
		}
		const uint32_t pendingTotal{ static_cast<uint32_t>(assets.pending.size() + pendingBindings) };
		const float timeout{ GCVarReadyTimeoutSeconds.Get() };
		if (elapsed >= static_cast<double>(timeout))
		{
			_startFailure = String{ StringView{ u8"Play 前の待ちが上限(" } };
			_startFailure += ToString(static_cast<uint64_t>(timeout)).ToView();
			_startFailure += StringView{ u8" 秒。CVar play.ReadyTimeoutSeconds)を超えました: 未到着の資産 " };
			_startFailure += ToString(assets.pending.size()).ToView();
			_startFailure += StringView{ u8" 件 / 物理の結線待ち " };
			_startFailure += ToString(pendingBindings).ToView();
			_startFailure += StringView{ u8" 件" };
			if (!assets.pending.empty())
			{
				_startFailure += StringView{ u8"(" };
				_startFailure += DescribeAssets(*_resources, Span<const ResourceId>{ assets.pending.data(), assets.pending.size() }).ToView();
				_startFailure += StringView{ u8")" };
			}
			ZEN_LOG(LogPlaySession, Error, u8"Play を始められません: {Reason}", _startFailure.GetData());
			_startState = PlayStartState::Failed;
			ResetReadinessWait();
			g_playPending = false; // 要求を捨てる(編集モードのまま)。次の Play 要求でまた待つ
			return false;
		}
		_startState = PlayStartState::WaitingForAssets;
		if (pendingTotal != _lastLoggedPending && (first || _lastLoggedPending == 0xFFFFFFFFu))
		{
			// 待ちに入った最初の 1 回だけ Info(件数の推移は毎フレーム出さない)。
			ZEN_LOG(LogPlaySession, Info, u8"Play: 資産の到着と物理の結線を待っています(資産 {Pending}/{Total} 件・結線 {Bindings} 件)",
				static_cast<uint64_t>(assets.pending.size()), static_cast<uint64_t>(assets.total), static_cast<uint64_t>(pendingBindings));
			_lastLoggedPending = pendingTotal;
		}
		return false;
	}

	void PlaySessionSubsystem::SetPlaying(const bool play)
	{
		if (_playing == play)
		{
			return;
		}
		_playing = play;
		_startState = play ? PlayStartState::Playing : PlayStartState::Idle;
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
