#include "GameControlOperations.h"

#include <ZnCore/Logging/Log.h>
#include <ZnCore/Strings/String.h>
#include <ZnEditorRuntime/PlaySessionSubsystem.h>
#include <ZnEditorRuntime/RuntimeOperationSubsystem.h>
#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameClock.h>
#include <ZnEngine/Gameplay/WorldGameSettings.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>
#include <ZnEntry/EngineLoop.h>
#include <ZnJson/JsonDocument.h>
#include <ZnScripting/ScriptHost.h>

#include <cstdio>

namespace zen
{
	ZEN_DEFINE_LOG_CATEGORY_STATIC(LogGameControl, Info, All);

	namespace
	{
		[[nodiscard]] StringView ToStringView(const std::u8string_view text) noexcept
		{
			return StringView{ text.data(), text.size() };
		}

		[[nodiscard]] std::u8string FormatTickJson(const uint64_t sessionId, const uint64_t tick, const bool paused,
			const std::u8string_view extra)
		{
			char buffer[160];
			const int length{ std::snprintf(buffer, sizeof(buffer), "{\"sessionId\":%llu,\"tick\":%llu,\"paused\":%s",
				static_cast<unsigned long long>(sessionId), static_cast<unsigned long long>(tick), paused ? "true" : "false") };
			std::u8string json{ reinterpret_cast<const char8_t*>(buffer), static_cast<size_t>(length) };
			if (!extra.empty())
			{
				json += u8',';
				json += extra;
			}
			json += u8'}';
			return json;
		}
	}

	GameControlOperations::GameControlOperations(EngineLoop& engineLoop, PlaySessionSubsystem& play,
		RuntimeOperationSubsystem& operations, ScriptHost* scriptHost, TickScheduler& tickScheduler)
		: _engineLoop{ engineLoop }
		, _play{ play }
		, _operations{ operations }
		, _scriptHost{ scriptHost }
		, _tickScheduler{ tickScheduler }
	{
		RegisterHandlers();
		// EndSimulation(Tick の同期点)の後で完了判定する = 応答の tick は「完了した tick」(GameVerificationLoop.md §2.1)。
		_updateTick.BindLambda([this](const TickInfo&) { Update(); });
		_updateTick.SetGroup(TickGroup::PreRender);
		_updateTick.SetDebugName(u8"GameControl.Update");
		_tickScheduler.Register(_updateTick);
		if (_scriptHost != nullptr)
		{
			// C# の応答 → エディタ(同じ requestId)。
			_scriptHost->SetRuntimeOperationReplyHandler(
				[](void* user, const uint64_t requestId, const int32_t ok, const char* resultJsonUtf8, const char* errorUtf8)
				{
					auto* const self{ static_cast<GameControlOperations*>(user) };
					self->OnManagedReply(requestId, ok != 0,
						std::u8string_view{ reinterpret_cast<const char8_t*>(resultJsonUtf8) },
						std::u8string_view{ reinterpret_cast<const char8_t*>(errorUtf8) });
				},
				this);
		}
	}

	GameControlOperations::~GameControlOperations()
	{
		_tickScheduler.Unregister(_updateTick);
		if (_scriptHost != nullptr)
		{
			_scriptHost->SetRuntimeOperationReplyHandler(nullptr, nullptr);
		}
	}

	void GameControlOperations::RegisterHandlers()
	{
		// game.reset { seed?, sessionId? } — Stop → Pause 予約 → Play → 門が開いて止まる(tick 0)まで待つ(§2.2)。
		_operations.Register(u8"game.reset", [this](const uint64_t requestId, const std::u8string_view params)
			{
				if (_reset.has_value())
				{
					_operations.Reply(requestId, false, {}, u8"game.reset is already in progress");
					return;
				}
				if (_step.has_value())
				{
					// 進行中の step はセッション終了で取り消す(§2.1)。
					_operations.Reply(_step->requestId, false, {}, u8"cancelled: game.reset started a new session");
					_step.reset();
				}
				if (_playtest.has_value())
				{
					CancelPlaytest(u8"cancelled: game.reset started a new session");
				}
				uint64_t seed{ 0 };
				JsonDocument document{};
				if (!params.empty() && document.Parse(ToStringView(params)))
				{
					const JsonValue root{ document.Root() };
					if (root.HasMember(u8"level"))
					{
						_operations.Reply(requestId, false, {},
							u8"level is not supported by game.reset yet: open the level in the editor first (stage 1)");
						return;
					}
					seed = static_cast<uint64_t>(root[u8"seed"].AsInt64(0));
				}
				++_sessionId;
				_reset = PendingReset{ .requestId = requestId, .phase = ResetPhase::Stopping, .frames = 0, .seed = seed };
				if (_play.IsPlaying())
				{
					_play.RequestStop();
				}
			});

		// game.step { ticks } — 正確に N tick 進めて返す(§2.1)。Pause していなければ Pause してから進める。
		_operations.Register(u8"game.step", [this](const uint64_t requestId, const std::u8string_view params)
			{
				World* const world{ _engineLoop.GetGameWorld() };
				WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
				if (clock == nullptr)
				{
					_operations.Reply(requestId, false, {}, u8"not playing: call game.reset first");
					return;
				}
				if (_reset.has_value() || _step.has_value())
				{
					_operations.Reply(requestId, false, {}, u8"another game.reset / game.step is in progress: wait for it");
					return;
				}
				if (_playtest.has_value())
				{
					_operations.Reply(requestId, false, {}, u8"playtest.run is in progress: wait for it or call playtest.cancel");
					return;
				}
				if (clock->GetStepMode() != WorldGameClock::StepMode::FixedStep)
				{
					_operations.Reply(requestId, false, {}, u8"step mode is 'last': run `play.stepmode fixed` first (§3)");
					return;
				}
				int64_t ticks{ 1 };
				JsonDocument document{};
				if (!params.empty() && document.Parse(ToStringView(params)))
				{
					ticks = document.Root()[u8"ticks"].AsInt64(1);
				}
				if (ticks < 1 || ticks > 1000000)
				{
					_operations.Reply(requestId, false, {}, u8"ticks must be in [1, 1000000]");
					return;
				}
				_step = PendingStep{ .requestId = requestId, .targetTick = clock->Tick() + static_cast<uint64_t>(ticks), .frames = 0 };
				_engineLoop.RequestSteps(static_cast<uint32_t>(ticks));
			});

		_operations.Register(u8"game.pause", [this](const uint64_t requestId, const std::u8string_view)
			{
				World* const world{ _engineLoop.GetGameWorld() };
				const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
				if (clock == nullptr)
				{
					_operations.Reply(requestId, false, {}, u8"not playing: call game.reset first");
					return;
				}
				_engineLoop.RequestPause();
				ReplyTick(requestId, clock->Tick(), u8"\"pauseRequested\":true");
			});

		_operations.Register(u8"game.resume", [this](const uint64_t requestId, const std::u8string_view)
			{
				World* const world{ _engineLoop.GetGameWorld() };
				const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
				if (clock == nullptr)
				{
					_operations.Reply(requestId, false, {}, u8"not playing: call game.reset first");
					return;
				}
				_engineLoop.RequestResume();
				ReplyTick(requestId, clock->Tick(), u8"\"pauseRequested\":false");
			});

		// C# 側のハンドラへ転送する operation(状態の主役は C#。GameVerificationLoop.md §5・§9)。
		// settings.* はユーザー設定(UserSettings.md §3.4 の 5。Play していなくても使える)。
		for (const char8_t* name : { u8"game.state", u8"game.hash", u8"playtest.list", u8"input.inject",
				 u8"settings.describe", u8"settings.get", u8"settings.set", u8"settings.reset" })
		{
			_operations.Register(name, [this, name](const uint64_t requestId, const std::u8string_view params)
				{
					(void)ForwardToManaged(requestId, name, params);
				});
		}

		// playtest.run { name } — 開始・終了・排他をここで持つ(§9.1)。Pause 中の tick で Resume を予約してから C# に始めさせるので、
		// 開始 tick は「今の tick」に固定される(エディタが別の要求で Resume してから送る形だと通信時間ぶん tick が進む)。
		_operations.Register(u8"playtest.run", [this](const uint64_t requestId, const std::u8string_view params)
			{
				World* const world{ _engineLoop.GetGameWorld() };
				const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
				if (clock == nullptr)
				{
					_operations.Reply(requestId, false, {}, u8"not playing: call game.reset first");
					return;
				}
				if (_reset.has_value() || _step.has_value())
				{
					_operations.Reply(requestId, false, {}, u8"another game.reset / game.step is in progress: wait for it");
					return;
				}
				if (_playtest.has_value())
				{
					std::u8string error{ u8"playtest.run is already in progress: " };
					error += _playtest->name;
					error += u8" (wait for it or call playtest.cancel)";
					_operations.Reply(requestId, false, {}, error);
					return;
				}
				std::u8string name{};
				JsonDocument document{};
				if (!params.empty() && document.Parse(ToStringView(params)))
				{
					const JsonValue value{ document.Root()[u8"name"] };
					if (value.IsString())
					{
						const StringView text{ value.AsString() };
						name.assign(reinterpret_cast<const char8_t*>(text.data()), text.size());
					}
				}
				if (name.empty())
				{
					_operations.Reply(requestId, false, {}, u8"params.name is required (see playtest.list)");
					return;
				}
				_playtest = PendingPlaytest{ .requestId = requestId, .phase = PlaytestPhase::Running, .name = name, .startTick = clock->Tick() };
				const int32_t result{ ForwardToManaged(requestId, u8"playtest.run", params) };
				if (result != 1 || !_playtest.has_value())
				{
					_playtest.reset(); // 受理されなかった(C# が同期で失敗を返した = OnManagedReply が既に応答済み)
					return;
				}
				if (_playtest->phase != PlaytestPhase::Running)
				{
					return; // await せずに同期で完了した(Pause 予約済み。Resume は要らない)
				}
				_engineLoop.RequestResume();
				ZEN_LOG(LogGameControl, Info, u8"[playtest.run] start: session {Session} tick {Tick}", _sessionId, clock->Tick());
			});

		// playtest.cancel — 実行中のシナリオを取り消す(結果は playtest.run 側に ok:false + cancelled で返る)。
		_operations.Register(u8"playtest.cancel", [this](const uint64_t requestId, const std::u8string_view)
			{
				if (!_playtest.has_value() || _playtest->phase != PlaytestPhase::Running)
				{
					_operations.Reply(requestId, true, u8"{\"cancelled\":false}");
					return;
				}
				// C# 側のタスクをキャンセルさせる(完了通知は playtest.run の requestId で届く)。
				const uint64_t internalId{ ++_internalRequestId };
				(void)ForwardToManaged(internalId, u8"playtest.cancel", u8"{}");
				std::u8string json{ u8"{\"cancelled\":true,\"name\":\"" };
				json += _playtest->name;
				json += u8"\"}";
				_operations.Reply(requestId, true, json);
			});
	}

	int32_t GameControlOperations::ForwardToManaged(const uint64_t requestId, const std::u8string_view name, const std::u8string_view params)
	{
		if (_scriptHost == nullptr)
		{
			_operations.Reply(requestId, false, {}, u8"script host is not running");
			return -1;
		}
		// sessionId はランタイムが注入する(C# が params から読む値の出どころを、エディタではなくここに固定する)。
		char prefix[64];
		const int prefixLength{ std::snprintf(prefix, sizeof(prefix), "{\"sessionId\":%llu", static_cast<unsigned long long>(_sessionId)) };
		std::u8string paramsText{ reinterpret_cast<const char8_t*>(prefix), static_cast<size_t>(prefixLength) };
		const size_t open{ params.find(u8'{') };
		const size_t close{ params.rfind(u8'}') };
		if (open != std::u8string_view::npos && close != std::u8string_view::npos && close > open)
		{
			const std::u8string_view inner{ params.substr(open + 1, close - open - 1) };
			bool blank{ true };
			for (const char8_t c : inner)
			{
				if (c != u8' ' && c != u8'\t' && c != u8'\r' && c != u8'\n') { blank = false; break; }
			}
			if (!blank)
			{
				paramsText += u8',';
				paramsText += inner;
			}
		}
		paramsText += u8'}';
		const std::u8string nameText{ name };
		const int32_t result{ _scriptHost->InvokeRuntimeOperation(requestId, nameText.c_str(), paramsText.c_str()) };
		if (result == 0)
		{
			std::u8string error{ u8"managed handler is missing for " };
			error += name;
			_operations.Reply(requestId, false, {}, error);
		}
		else if (result < 0)
		{
			_operations.Reply(requestId, false, {}, u8"script host is not running");
		}
		return result;
	}

	void GameControlOperations::OnManagedReply(const uint64_t requestId, const bool ok, const std::u8string_view resultJson, const std::u8string_view error)
	{
		if (_hashRequestId != 0 && requestId == _hashRequestId)
		{
			_hashCapture.assign(resultJson);
			_hashCaptured = ok;
			return;
		}
		if (_playtest.has_value() && requestId == _playtest->requestId)
		{
			if (_playtest->phase == PlaytestPhase::Running && !ok && (resultJson.empty() || resultJson == u8"{}"))
			{
				// 開始できなかった(見つからない・実行中・not playing 等)= 同期の失敗。そのまま返して忘れる。
				_operations.Reply(requestId, false, {}, error);
				_playtest.reset();
				return;
			}
			// 完了通知(tick の途中で届く)。Pause を予約し、実効 Pause の同期点で hash を付けて返す(Update)。
			_playtest->phase = PlaytestPhase::Finishing;
			_playtest->ok = ok;
			_playtest->resultJson.assign(resultJson);
			_playtest->error.assign(error);
			_engineLoop.RequestPause();
			return;
		}
		if (requestId >= kInternalRequestBase)
		{
			return; // 内部要求(playtest.cancel の転送など)の応答はエディタへ流さない
		}
		_operations.Reply(requestId, ok, resultJson, error);
	}

	std::u8string GameControlOperations::QueryHashNow()
	{
		if (_scriptHost == nullptr)
		{
			return {};
		}
		_hashRequestId = ++_internalRequestId;
		_hashCapture.clear();
		_hashCaptured = false;
		(void)ForwardToManaged(_hashRequestId, u8"game.hash", u8"{}");
		_hashRequestId = 0;
		if (!_hashCaptured)
		{
			return {};
		}
		JsonDocument document{};
		if (!document.Parse(ToStringView(_hashCapture)))
		{
			return {};
		}
		const JsonValue value{ document.Root()[u8"hash"] };
		if (!value.IsString())
		{
			return {};
		}
		const StringView text{ value.AsString() };
		return std::u8string{ reinterpret_cast<const char8_t*>(text.data()), text.size() };
	}

	void GameControlOperations::FinishPlaytest(const uint64_t tick)
	{
		PendingPlaytest playtest{ std::move(*_playtest) };
		_playtest.reset();
		const std::u8string hash{ QueryHashNow() };
		// C# の結果 JSON(オブジェクト)の末尾に同期点の値を足す。
		std::u8string json{ playtest.resultJson.empty() ? std::u8string{ u8"{}" } : playtest.resultJson };
		const size_t close{ json.rfind(u8'}') };
		if (close == std::u8string::npos)
		{
			json = u8"{}";
		}
		std::u8string extra{};
		{
			char buffer[160];
			const uint64_t ticks{ tick >= playtest.startTick ? tick - playtest.startTick : 0 };
			const int length{ std::snprintf(buffer, sizeof(buffer), "\"sessionId\":%llu,\"startTick\":%llu,\"endTick\":%llu,\"ticks\":%llu,\"hash\":\"",
				static_cast<unsigned long long>(_sessionId), static_cast<unsigned long long>(playtest.startTick),
				static_cast<unsigned long long>(tick), static_cast<unsigned long long>(ticks)) };
			extra.assign(reinterpret_cast<const char8_t*>(buffer), static_cast<size_t>(length));
			extra += hash;
			extra += u8"\"";
		}
		const size_t open{ json.find(u8'{') };
		const bool empty{ open != std::u8string::npos && json.rfind(u8'}') == open + 1 };
		json.insert(json.rfind(u8'}'), (empty ? u8"" : u8",") + extra);
		ZEN_LOG(LogGameControl, Info, u8"[playtest.run] done: ok={Ok} ticks={Ticks}", playtest.ok, tick - playtest.startTick);
		_operations.Reply(playtest.requestId, playtest.ok, json, playtest.error);
	}

	void GameControlOperations::CancelPlaytest(const std::u8string_view reason)
	{
		if (!_playtest.has_value())
		{
			return;
		}
		if (_playtest->phase == PlaytestPhase::Running)
		{
			const uint64_t internalId{ ++_internalRequestId };
			(void)ForwardToManaged(internalId, u8"playtest.cancel", u8"{}");
		}
		const uint64_t requestId{ _playtest->requestId };
		_playtest.reset();
		_operations.Reply(requestId, false, {}, reason);
	}

	void GameControlOperations::ReplyTick(const uint64_t requestId, const uint64_t tick, const std::u8string_view extraJson)
	{
		World* const world{ _engineLoop.GetGameWorld() };
		const WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };
		const bool paused{ clock != nullptr && clock->IsPauseEffective() };
		_operations.Reply(requestId, true, FormatTickJson(_sessionId, tick, paused, extraJson));
	}

	void GameControlOperations::FailPending(const std::u8string_view reason)
	{
		if (_reset.has_value())
		{
			_operations.Reply(_reset->requestId, false, {}, reason);
			_reset.reset();
		}
		if (_step.has_value())
		{
			_operations.Reply(_step->requestId, false, {}, reason);
			_step.reset();
		}
		CancelPlaytest(reason);
	}

	void GameControlOperations::Update()
	{
		World* const world{ _engineLoop.GetGameWorld() };
		WorldGameClock* const clock{ world != nullptr ? FindGameClock(*world) : nullptr };

		if (_reset.has_value())
		{
			PendingReset& reset{ *_reset };
			++reset.frames;
			switch (reset.phase)
			{
			case ResetPhase::Stopping:
				if (!_play.IsPlaying() && world == nullptr)
				{
					// 起動構成へ seed を書く(EnterPlay で game world へ写る。0 = 実時間から決める)。
					if (WorldGameSettings* const settings{ _engineLoop.GetEditorWorld().Subsystems().Get<WorldGameSettings>() })
					{
						settings->seed = reset.seed;
					}
					// Pause を先に要求してから Play: 次の FrameBegin で EnterPlay → ApplyPauseCommands の順に反映され、
					// 門が閉じていれば予約、既に開いていれば(構成なし)その場で実効 Pause になる(PlayPause.md §5)。
					_engineLoop.RequestPause();
					_play.RequestPlay();
					reset.phase = ResetPhase::Starting;
				}
				break;
			case ResetPhase::Starting:
				if (_play.IsPlaying() && clock != nullptr)
				{
					reset.phase = ResetPhase::WaitReady;
				}
				else if (_play.GetStartState() == PlayStartState::Failed)
				{
					// Play 前の閉包の待ちが上限を超えた(PlayPathUnificationPlan.md D2)。理由(未到着の資産)をそのまま返す。
					const String& failure{ _play.GetStartFailure() };
					std::u8string reason{ u8"game.reset failed: " };
					reason.append(failure.GetData(), failure.Len());
					FailPending(reason);
					return;
				}
				break;
			case ResetPhase::WaitReady:
				if (clock != nullptr && clock->IsPauseEffective())
				{
					ZEN_LOG(LogGameControl, Info, u8"[game.reset] ready: session {Session} tick {Tick}", _sessionId, clock->Tick());
					const uint64_t requestId{ reset.requestId };
					_reset.reset();
					ReplyTick(requestId, clock != nullptr ? clock->Tick() : 0u,
						u8"\"readyFrames\":0"); // 実時間は返さない(§3)。フレーム数は診断用
				}
				break;
			}
			if (_reset.has_value() && reset.frames > kResetTimeoutFrames)
			{
				FailPending(u8"game.reset timed out: the game did not reach Ready (startup failed? see the runtime log)");
			}
			return;
		}

		if (_playtest.has_value())
		{
			if (clock == nullptr)
			{
				// Play が止まった(C# 側は CancelAll で完了通知を出しているが、同期点はもう無い)。
				if (_playtest->phase == PlaytestPhase::Finishing)
				{
					FinishPlaytest(0);
				}
				else
				{
					CancelPlaytest(u8"cancelled: play stopped");
				}
				return;
			}
			if (_playtest->phase == PlaytestPhase::Finishing && clock->IsPauseEffective())
			{
				FinishPlaytest(clock->Tick()); // 実効 Pause の同期点 = game.hash と同じ状態でハッシュを取る
			}
			return;
		}

		if (_step.has_value())
		{
			PendingStep& step{ *_step };
			++step.frames;
			if (clock == nullptr)
			{
				FailPending(u8"game.step cancelled: play stopped");
				return;
			}
			if (clock->Tick() >= step.targetTick)
			{
				const uint64_t requestId{ step.requestId };
				_step.reset();
				ReplyTick(requestId, clock->Tick());
			}
			else if (step.frames > kStepTimeoutFrames)
			{
				FailPending(u8"game.step timed out: ticks are not advancing (is the world scale 0 or the gate closed?)");
			}
		}
	}
}
