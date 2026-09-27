#pragma once
#include <ZnEngine/Tick/TickScheduler.h>

#include <cstdint>
#include <optional>
#include <string>
#include <string_view>

namespace zen
{
	class EngineLoop;
	class PlaySessionSubsystem;
	class RuntimeOperationSubsystem;
	class ScriptHost;

	/**
	* 検証ループの実行の境界(Docs/Design/GameVerificationLoop.md §2): `game.reset` / `game.step` / `game.pause` / `game.resume` /
	* `playtest.run` / `playtest.cancel` を RuntimeOperationSubsystem へ登録し、tick を待つ要求をフレームの終わり(EndSimulation の後)で
	* 完了させる。C# 側が持つ operation(`game.state` / `game.hash` / `playtest.list` / `input.inject`)は ScriptHost へ転送する
	* (転送する params には常にこのランタイムの `sessionId` を注入する = C# が見る sessionId の出どころはランタイム)。
	*
	* プレイテスト(§9)は**開始・終了・排他をここで持つ**: `playtest.run` は Pause 中の tick で Resume を予約してから C# に
	* シナリオを始めさせ(開始 tick は通信時間に依らない)、C# の完了通知を受けたら Pause を予約し、**実効 Pause になった同期点**で
	* `game.hash` と同じハッシュ(C# `game.hash`)を取って結果に付けて返す。同時に 1 本(2 本目は即失敗)。`playtest.cancel` /
	* `game.reset` / Play 停止で取り消す(結果は `ok:false` + 理由)。
	*
	* 合成ルート(Launcher)が生成する。EditorRuntime → Entry の逆依存を作らないため Entry に置く。
	*/
	class GameControlOperations final
	{
	public:
		GameControlOperations(EngineLoop& engineLoop, PlaySessionSubsystem& play, RuntimeOperationSubsystem& operations,
			ScriptHost* scriptHost, TickScheduler& tickScheduler);
		~GameControlOperations();

		GameControlOperations(const GameControlOperations&) = delete;
		GameControlOperations& operator=(const GameControlOperations&) = delete;

	private:
		enum class ResetPhase : uint8_t
		{
			Stopping, // Play 中なら Stop を要求し、編集モードへ戻るのを待つ
			Starting, // Pause を予約して Play を要求する
			WaitReady, // 門が開いて実効 Pause になる(tick 0)のを待つ
		};
		struct PendingReset final
		{
			uint64_t requestId{ 0 };
			ResetPhase phase{ ResetPhase::Stopping };
			uint32_t frames{ 0 }; // 経過フレーム(timeout 用)
			uint64_t seed{ 0 };
		};
		struct PendingStep final
		{
			uint64_t requestId{ 0 };
			uint64_t targetTick{ 0 };
			uint32_t frames{ 0 };
		};
		enum class PlaytestPhase : uint8_t
		{
			Running,   // C# のシナリオが tick を待ちながら進んでいる(Resume 予約済み)
			Finishing, // C# の完了通知を受けた。Pause を予約し、実効 Pause の同期点でハッシュを取って返す
		};
		struct PendingPlaytest final
		{
			uint64_t requestId{ 0 };
			PlaytestPhase phase{ PlaytestPhase::Running };
			std::u8string name{};
			uint64_t startTick{ 0 };
			// C# の完了通知(Finishing で使う)。
			bool ok{ false };
			std::u8string resultJson{};
			std::u8string error{};
		};

		static constexpr uint32_t kResetTimeoutFrames{ 60 * 120 }; // 準備完了を待つ上限(実時間ではなくフレーム)
		static constexpr uint32_t kStepTimeoutFrames{ 60 * 600 };
		/** ハッシュ取得の内部 requestId(エディタの requestId 空間と衝突しない上位ビット)。 */
		static constexpr uint64_t kInternalRequestBase{ 0xF000000000000000ull };

		void RegisterHandlers();
		void Update(); // PreRender(EndSimulation の後): 待ち要求の完了判定
		void ReplyTick(uint64_t requestId, uint64_t tick, std::u8string_view extraJson = {});
		void FailPending(std::u8string_view reason);
		/** C# のハンドラへ転送する(params に sessionId を注入)。戻り値 = InvokeRuntimeOperation の結果(1 = 受理)。 */
		int32_t ForwardToManaged(uint64_t requestId, std::u8string_view name, std::u8string_view params);
		/** C# からの応答(requestId 相関)。プレイテストの完了と内部のハッシュ取得はここで横取りする。 */
		void OnManagedReply(uint64_t requestId, bool ok, std::u8string_view resultJson, std::u8string_view error);
		/** 実効 Pause の同期点: C# の game.hash を同期で呼んで "hash" を取る(取れなければ空)。 */
		[[nodiscard]] std::u8string QueryHashNow();
		/** プレイテストの最終応答(C# の結果 JSON に hash / endTick / ticks / cancelled を足す)。 */
		void FinishPlaytest(uint64_t tick);
		void CancelPlaytest(std::u8string_view reason);

		EngineLoop& _engineLoop;
		PlaySessionSubsystem& _play;
		RuntimeOperationSubsystem& _operations;
		ScriptHost* _scriptHost;
		TickScheduler& _tickScheduler;
		TickFunction _updateTick{};
		std::optional<PendingReset> _reset{};
		std::optional<PendingStep> _step{};
		std::optional<PendingPlaytest> _playtest{};
		uint64_t _sessionId{ 0 }; // game.reset ごとに +1(古いセッションへの要求を拒否する)
		uint64_t _internalRequestId{ kInternalRequestBase };
		// QueryHashNow の受け皿(同期呼び出しの間だけ有効)。
		uint64_t _hashRequestId{ 0 };
		std::u8string _hashCapture{};
		bool _hashCaptured{ false };
	};
}
