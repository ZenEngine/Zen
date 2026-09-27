#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Entity/WorldSubsystem.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZEN_REFLECT_BODY(WorldSubsystem の型キー=TypeInfo)

#include <cstdint>

namespace zen
{
	class World;

	/**
	* GameWorld の時計(Docs/Design/GameTime.md §1 の段階 1 と PlayPause.md)。時計の木のうち
	* 「ゲーム時間」「UI 時間」「ワールド時間」「環境時計」を持つ(実時間は EngineLoop の壁時計)。
	*
	* - ゲーム時間はデバッグ用の Pause/Step だけで止まる。倍率は持たない。
	* - **実効 Pause = Pause 要求 && WorldGameplayGate が開いている**。門が閉じている間(起動準備・World 切り替え)は
	*   予約のまま止めない(PlayPause.md §5)。門の書き手は GameSession のまま(本クラスは門を読むだけ)。
	* - フレーム先頭(<see cref="BeginFrame"/>)で「このフレームは進めるか」と Step の消費を確定する。ただし
	*   実効 Pause は各消費者が**その時点で**評価する(門はフレームの途中 = C# の Update の中で開き得るため)。
	*   予約中に門が開いたら、そのフレームの残りは進めない(<see cref="IsAdvancing"/> が false になる)。
	* - time は delta の**積算**(倍率を変えても飛ばない)。積算は <see cref="EndSimulation"/> で行う
	*   (フレームの途中で止まった場合は、そのフレームは進めなかったものとして積まない)。
	* - 段階 1 ではワールド倍率 = 1、環境時計 = ワールド時間(倍率の要求 = 演出 API は段階 2)。
	*
	* 時計を持たない World(EditorWorld・プレビュー)では、下のヘルパは実時間の dt をそのまま返す。
	*/
	class ZNENGINE_API WorldGameClock final : public WorldSubsystem
	{
		ZEN_REFLECT_BODY() // WorldSubsystem の型キー(フィールド登録なし=識別のみ)
	public:
		/** Step 1 回で進めるゲーム時間の幅の決め方(PlayPause.md §8)。 */
		enum class StepMode : uint8_t
		{
			FixedStep,     // 物理の固定刻み(既定)
			LastNormalDelta, // 最後の通常実行フレームで採用した dt(上限 = 固定刻み × 最大ステップ数)
		};

		explicit WorldGameClock(World& world) noexcept;
		~WorldGameClock() override;

		WorldGameClock(const WorldGameClock&) = delete;
		WorldGameClock& operator=(const WorldGameClock&) = delete;

		//--- 構成(Play 開始時に EngineLoop が設定する)---
		/** 固定刻みの正本(物理設定)と、1 フレームで物理が進められる最大ステップ数。Step 幅の計算に使う。 */
		void SetFixedStep(float fixedDeltaSeconds, uint32_t maxStepsPerFrame) noexcept;
		/** 時刻の基準(Play 開始時点の編集用ワールドの時刻)。描画の時刻が Play 開始で巻き戻らない。 */
		void SetStartTime(double startSeconds) noexcept;
		void SetStepMode(StepMode mode) noexcept { _stepMode = mode; }
		[[nodiscard]] StepMode GetStepMode() const noexcept { return _stepMode; }

		//--- 操作(コマンドはフレーム先頭で反映する。EngineLoop が BeginFrame の直前に呼ぶ)---
		void SetPauseRequested(bool requested) noexcept;
		[[nodiscard]] bool IsPauseRequested() const noexcept { return _pauseRequested; }
		/** Step を積む。Pause していなければ Pause してから積む(PlayPause.md §10)。 */
		void RequestSteps(uint32_t count) noexcept;
		[[nodiscard]] uint32_t PendingSteps() const noexcept { return _pendingSteps; }

		//--- フレーム ---
		/** フレーム先頭: 進めるか・Step の消費・このフレームのゲーム時間の delta を確定する。 */
		void BeginFrame(float realDeltaSeconds) noexcept;
		/** シミュレーション位相の後(描画の時刻を配る前): そのフレームで実際に進んだ分を time へ積む。 */
		void EndSimulation() noexcept;

		//--- 問い合わせ(実効 Pause はその時点で評価する)---
		/** 門が開いていて Pause 要求がある = ゲームを止める状態(予約ではない)。 */
		[[nodiscard]] bool IsPauseEffective() const noexcept;
		/** 門が閉じていて Pause 要求がある = 予約(準備完了で止まる)。 */
		[[nodiscard]] bool IsPauseReserved() const noexcept;
		/** このフレームのこの時点でゲームを進めてよいか(止まったフレーム・途中で止まったフレームは false)。 */
		[[nodiscard]] bool IsAdvancing() const noexcept;
		/** このフレームは Step を消費したか。 */
		[[nodiscard]] bool IsStepFrame() const noexcept { return _stepThisFrame; }
		/**
		* simulation tick 番号(Docs/Design/GameVerificationLoop.md §1・§3)。門が開いてから、ゲームを進めたフレームごとに
		* +1(EndSimulation で確定)。準備中(門が閉じている間)と止まったフレームでは増えない。準備完了の瞬間に止まった
		* フレームも増えない = 「準備完了・未開始」が tick 0。
		*/
		[[nodiscard]] uint64_t Tick() const noexcept { return _tick; }

		[[nodiscard]] float GameDeltaSeconds() const noexcept;
		[[nodiscard]] float UiDeltaSeconds() const noexcept { return GameDeltaSeconds(); }
		[[nodiscard]] float WorldDeltaSeconds() const noexcept { return GameDeltaSeconds() * _worldScale; }
		[[nodiscard]] float EnvironmentDeltaSeconds() const noexcept { return WorldDeltaSeconds(); }

		[[nodiscard]] double GameTimeSeconds() const noexcept { return _gameTime; }
		[[nodiscard]] double WorldTimeSeconds() const noexcept { return _worldTime; }
		/** 環境の現象(風・植生・海・雲・フォグ)と描画の時刻が読む時計(段階 1 ではワールド時間と同じ値)。 */
		[[nodiscard]] double EnvironmentTimeSeconds() const noexcept { return _environmentTime; }

		/** 最後の通常実行フレームで採用した dt(Pause 中・Step では更新しない)。まだ無ければ 0。 */
		[[nodiscard]] float LastNormalDeltaSeconds() const noexcept { return _lastNormalDelta; }
		/** 今の設定での Step 幅。 */
		[[nodiscard]] float StepWidthSeconds() const noexcept;

	private:
		bool _pauseRequested{ false };
		uint32_t _pendingSteps{ 0 };
		StepMode _stepMode{ StepMode::FixedStep };

		float _fixedDelta{ 1.0f / 60.0f };
		uint32_t _maxStepsPerFrame{ 4 };

		//--- フレーム先頭で確定する値 ---
		bool _frameAdvancing{ true };  // フレーム先頭の時点で進めるフレームだったか(Step を含む)
		bool _stepThisFrame{ false };
		float _frameDelta{ 0.0f };     // 進める場合のゲーム時間の delta
		float _lastNormalDelta{ 0.0f };

		float _worldScale{ 1.0f };     // 段階 1 では常に 1(倍率の要求は段階 2)

		double _gameTime{ 0.0 };
		double _worldTime{ 0.0 };
		double _environmentTime{ 0.0 };
		uint64_t _tick{ 0 };
	};

	/** その World の時計を返す(持たなければ nullptr)。 */
	[[nodiscard]] ZNENGINE_API WorldGameClock* FindGameClock(World& world) noexcept;
	[[nodiscard]] ZNENGINE_API const WorldGameClock* FindGameClock(const World& world) noexcept;

	/**
	* その World でゲームを進めてよいか(時計を持たない World は常に true)。止まったフレーム・
	* 準備完了の瞬間に止まったフレームの残りでは false。
	*/
	[[nodiscard]] ZNENGINE_API bool IsGameAdvancing(const World& world) noexcept;

	/**
	* その World のワールド時間の delta(物理・アニメ・カメラが使う)。時計を持たない World は
	* <paramref name="realDeltaSeconds"/> をそのまま返す。止まったフレームは 0。
	*/
	[[nodiscard]] ZNENGINE_API float WorldDeltaSeconds(const World& world, float realDeltaSeconds) noexcept;

	/** その World の UI 時間の delta(ゲーム UI)。時計を持たない World は実時間の dt。 */
	[[nodiscard]] ZNENGINE_API float UiDeltaSeconds(const World& world, float realDeltaSeconds) noexcept;
}
