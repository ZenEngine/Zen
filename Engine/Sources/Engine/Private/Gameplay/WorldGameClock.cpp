#include <ZnEngine/Gameplay/WorldGameClock.h>

#include <ZnEngine/Entity/World.h>
#include <ZnEngine/Gameplay/WorldGameplayGate.h>

#include <algorithm>

namespace zen
{
	ZEN_BEGIN_REFLECT_CLASS(WorldGameClock)
	ZEN_END_REFLECT(WorldGameClock)

	WorldGameClock::WorldGameClock(World& world) noexcept
		: WorldSubsystem{ world }
	{
	}

	WorldGameClock::~WorldGameClock() = default;

	void WorldGameClock::SetFixedStep(const float fixedDeltaSeconds, const uint32_t maxStepsPerFrame) noexcept
	{
		_fixedDelta = fixedDeltaSeconds > 0.0f ? fixedDeltaSeconds : 1.0f / 60.0f;
		_maxStepsPerFrame = (std::max)(maxStepsPerFrame, 1u);
	}

	void WorldGameClock::SetStartTime(const double startSeconds) noexcept
	{
		_gameTime = startSeconds;
		_worldTime = startSeconds;
		_environmentTime = startSeconds;
	}

	void WorldGameClock::SetPauseRequested(const bool requested) noexcept
	{
		_pauseRequested = requested;
		if (!requested)
		{
			_pendingSteps = 0; // 再開したら積み残しの Step は捨てる(次の Pause で勝手に進まない)
		}
	}

	void WorldGameClock::RequestSteps(const uint32_t count) noexcept
	{
		_pauseRequested = true;
		// 連打で積み上がり過ぎないよう上限を持つ(1 フレームに 1 つずつ消費する)。
		_pendingSteps = (std::min)(_pendingSteps + count, 1024u);
	}

	void WorldGameClock::BeginFrame(const float realDeltaSeconds) noexcept
	{
		const float realDelta{ (std::max)(realDeltaSeconds, 0.0f) };
		_stepThisFrame = false;
		if (IsPauseEffective())
		{
			if (_pendingSteps > 0)
			{
				--_pendingSteps;
				_stepThisFrame = true;
				_frameAdvancing = true;
				_frameDelta = StepWidthSeconds();
			}
			else
			{
				_frameAdvancing = false;
				_frameDelta = 0.0f;
			}
			return; // Pause 中・Step では「直前の dt」を更新しない(ボタンの間隔を Step 幅に混ぜない)
		}
		// 通常の実行フレーム(予約中を含む = 門が閉じている間はゲームを止めない)。
		_frameAdvancing = true;
		_frameDelta = realDelta;
		_lastNormalDelta = realDelta;
	}

	void WorldGameClock::EndSimulation() noexcept
	{
		const float gameDelta{ GameDeltaSeconds() };
		_gameTime += gameDelta;
		_worldTime += static_cast<double>(gameDelta) * _worldScale;
		_environmentTime = _worldTime; // 段階 1: 環境時計 = ワールド時間
		// simulation tick: 門が開いていて、このフレームで実際に進めたときだけ数える(GameVerificationLoop.md §3)。
		if (IsAdvancing() && IsGameplayOpen(GetWorld()))
		{
			++_tick;
		}
	}

	bool WorldGameClock::IsPauseEffective() const noexcept
	{
		return _pauseRequested && IsGameplayOpen(GetWorld());
	}

	bool WorldGameClock::IsPauseReserved() const noexcept
	{
		return _pauseRequested && !IsGameplayOpen(GetWorld());
	}

	bool WorldGameClock::IsAdvancing() const noexcept
	{
		if (!_frameAdvancing)
		{
			return false;
		}
		if (_stepThisFrame)
		{
			return true;
		}
		// フレーム先頭では進めるフレームだったが、その後に門が開いて予約 Pause が実効になった
		// (準備完了の瞬間)。そのフレームの残りは進めない(PlayPause.md §5)。
		return !IsPauseEffective();
	}

	float WorldGameClock::GameDeltaSeconds() const noexcept
	{
		return IsAdvancing() ? _frameDelta : 0.0f;
	}

	float WorldGameClock::StepWidthSeconds() const noexcept
	{
		if (_stepMode == StepMode::LastNormalDelta && _lastNormalDelta > 0.0f)
		{
			// 大きな処理落ちの dt は、物理が 1 フレームで進められる最大量で打ち切る
			// (それ以上は通常の実行でも物理側で切り捨てられ、実行時の再現にならない)。
			return (std::min)(_lastNormalDelta, _fixedDelta * static_cast<float>(_maxStepsPerFrame));
		}
		return _fixedDelta; // 既定 / 実行履歴が無い場合
	}

	WorldGameClock* FindGameClock(World& world) noexcept
	{
		return world.Subsystems().Get<WorldGameClock>();
	}

	const WorldGameClock* FindGameClock(const World& world) noexcept
	{
		return world.Subsystems().Get<WorldGameClock>();
	}

	bool IsGameAdvancing(const World& world) noexcept
	{
		const WorldGameClock* const clock{ FindGameClock(world) };
		return clock == nullptr || clock->IsAdvancing();
	}

	float WorldDeltaSeconds(const World& world, const float realDeltaSeconds) noexcept
	{
		const WorldGameClock* const clock{ FindGameClock(world) };
		return clock != nullptr ? clock->WorldDeltaSeconds() : realDeltaSeconds;
	}

	float UiDeltaSeconds(const World& world, const float realDeltaSeconds) noexcept
	{
		const WorldGameClock* const clock{ FindGameClock(world) };
		return clock != nullptr ? clock->UiDeltaSeconds() : realDeltaSeconds;
	}
}
