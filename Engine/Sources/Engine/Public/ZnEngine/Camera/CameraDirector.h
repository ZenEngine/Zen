#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Camera/CameraFrame.h>
#include <ZnEngine/Camera/CameraTransition.h>
#include <ZnEngine/CameraState.h>
#include <ZnEngine/Entity/EntityHandle.h>
#include <cstdint>

namespace zen
{
	class World;

	/**
	* 1 つの論理視点(View)の「今どのカメラを映すか」を受け取り、ブレンドして CameraFrame を確定する
	* **唯一の書き手**。判断(どれを映すか)は呼び手(ゲーム C# / Sequence / コンソール)が明示し、
	* ここは決定を実行するだけ = 優先順位表・スタック・handle 台帳は持たない(本体は薄く、Rig/選択器は
	* 上位パッケージ。Docs/Design/CameraModel.md §12)。
	*
	* source の解決順(固定 2 段+フォールバック):
	*   1. override スロット(Sequence のカメラカット。有効な間は最優先。無効になれば自動で下へ戻る)
	*   2. 明示ターゲット(SetTarget)
	*   3. 自動: World 内で最初に見つかった CameraComponent(ターゲット未指定のレベルがそのまま映る)
	*   4. どれも無ければ fallback 視点(possess 時点の編集側視点など)
	* source = TransformComponent(ワールド姿勢)+ CameraComponent(投影種別・FOV 度・正射影の高さと奥行き)。
	* 透視の near/far は fallback から引き継ぐ。投影種別が違う source の間はブレンドせずカット(discontinuitySerial を進める)。
	*
	* 遷移の契約(CameraModel.md §6-1 の標準 profile):
	*   - winner が変わったときだけ遷移する。同じ source を再指定しても再遷移しない。
	*   - duration>0: 出側は Live(旧 source が動き続ける)、入側は評価時刻の Live。到着で入側に厳密一致。
	*   - ブレンド中の割込み: 現在の合成値から新 source へ再遷移(RebaseFromComposite)。時計は巻き戻さない。
	*   - 出側 source が消えたら直前の値を凍結して継続。入側が消えたら再選択し、Cut で移る。
	*   - duration<=0 = Cut = discontinuitySerial を進める(履歴リセットの根拠)。
	* 1 評価時刻に Advance は 1 回(呼ぶのは View の消費者=GameViewportClient::LateUpdate。複数出力で共有する
	* 場合は合成ルートが 1 回に束ねる)。World を持たない=Advance の引数で受ける。
	*/
	class ZNENGINE_API CameraDirector final
	{
	public:
		CameraDirector();

		/** source が無いときの視点。透視の near/far の供給元でもある(source は位置/回転/レンズを上書きする)。 */
		void SetFallback(const CameraState& fallback);
		[[nodiscard]] const CameraState& Fallback() const noexcept { return _fallback; }

		/** 明示ターゲット。次の Advance で winner が変わるなら spec で遷移する(同じなら何もしない)。 */
		void SetTarget(EntityHandle entity, const CameraTransitionSpec& spec);
		/** 明示ターゲットを外す(自動選択へ戻る)。 */
		void ClearTarget(const CameraTransitionSpec& spec);
		[[nodiscard]] EntityHandle Target() const noexcept { return _target; }
		[[nodiscard]] bool HasTarget() const noexcept { return _target.raw != 0; }

		/** override スロット(Sequence のカメラカット用。ターゲットより優先)。 */
		void SetOverride(EntityHandle entity, const CameraTransitionSpec& spec);
		void ClearOverride(const CameraTransitionSpec& spec);
		[[nodiscard]] bool HasOverride() const noexcept { return _override.raw != 0; }

		/** 明示の不連続(テレポート等)。進行中のブレンドを捨てて入側へ即着地し、通し番号を進める。 */
		void Cut();

		/** 1 評価時刻ぶん進めて Frame を確定する(dt 秒。負/NaN は 0 扱い)。 */
		void Advance(World& world, float deltaSeconds);

		[[nodiscard]] const CameraFrame& Frame() const noexcept { return _frame; }
		[[nodiscard]] bool IsBlending() const noexcept { return _blending; }
		/** 現在の winner(入側)。無効ハンドル = source 無し(fallback 表示中)。 */
		[[nodiscard]] EntityHandle Current() const noexcept { return _current; }

		/**
		* entity の Transform(ワールド合成)+CameraComponent から視点を作る(状態は変えない)。成立しなければ false。
		* 次のショットのカメラの見え方を切り替える前に先読みするのにも使う(IViewPresentation::PrefetchCamera)。
		*/
		[[nodiscard]] bool SampleSource(World& world, EntityHandle entity, CameraState& outState) const;

	private:
		[[nodiscard]] EntityHandle ResolveWinner(World& world) const;
		void BeginTransition(World& world, EntityHandle winner, const CameraTransitionSpec& spec);

		CameraState _fallback{};
		CameraFrame _frame{};
		EntityHandle _current{};   // 入側(選択中)
		EntityHandle _target{};
		EntityHandle _override{};
		// コマンドに添えられた遷移指定(winner が変わる次の Advance で消費。変わらなければ捨てる)
		CameraTransitionSpec _pendingSpec{};
		bool _pendingCommand{ false };
		// 進行中のブレンド
		bool _blending{ false };
		float _elapsedSeconds{ 0.0f };
		CameraTransitionSpec _spec{};
		EntityHandle _outgoing{};          // Live 出側(無効なら凍結値を使う)
		CameraState _outgoingState{};      // 出側の直近の値(Live 中も毎回更新=消失時にそのまま凍結)
		uint32_t _serial{ 0 };
		bool _everResolved{ false };
		bool _hasOutput{ false }; // _frame に一度でも書いたか(投影の種類の変化 = 不連続の判定用)
	};
}
