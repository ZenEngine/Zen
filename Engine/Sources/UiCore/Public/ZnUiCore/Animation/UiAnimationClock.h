#pragma once

#include <ZnCore/Containers/SlotMap.h>
#include <ZnUiCore/Animation/UiAnimatedValue.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiWidget;

	/** 1本の稼働遷移(スロットへ値を書き戻す)。 */
	struct UiTweenTrack final
	{
		UiAnimatedValue* slot{ nullptr };
		UiWidget* owner{ nullptr };
		UiAnimationHandle self{};
		float from[4]{};
		float to[4]{};
		float elapsed{ 0.0f };
		float duration{ 0.0f };
		UiEasing easing{ UiEasing::Linear };
		uint8_t count{ 1 };
		bool affectsLayout{ false };
	};

	/**
	* UIアニメーションの時間の所有者(UiRoot が1個持つ)。
	*
	* - Start は「現在有効値のスナップショット」から target への tween を開始する(中断可能遷移:
	*   稼働中に再 Start されると、今見えている値から新しい目標へ滑らかに繋がる)。
	* - Tick(フレームに1回、binding Flush の後・レイアウトの前)が全トラックを前進させ、
	*   所有ウィジェットを dirty 化する。完了したトラックはスロットのベース値を確定して返却する。
	* - トラックはプール(slot_map)所有。スロット(UiAnimatedValue)の破棄で自動停止する。
	*/
	class ZNUICORE_API UiAnimationClock final
	{
	public:
		UiAnimationClock() = default;
		~UiAnimationClock();

		UiAnimationClock(const UiAnimationClock&) = delete;
		UiAnimationClock& operator=(const UiAnimationClock&) = delete;

		/** slot の現在有効値から target へ遷移を開始する(稼働中なら retarget)。 */
		void Start(
			UiAnimatedValue& slot, Span<const float> target, float duration, UiEasing easing,
			UiWidget& owner, bool affectsLayout);

		/** 稼働トラックを止める(スロットの現在値はベースへ確定しない=呼び側が決める)。 */
		void Stop(UiAnimationHandle handle);

		/** 全トラックを前進させる。完了トラックはベース値を確定して返却する。 */
		void Tick(float deltaSeconds);

		[[nodiscard]] bool HasActiveTracks() const noexcept { return _tracks.size() > 0; }

	private:
		/** トラック⇔スロットの相互参照を断つ(スロット側の稼働フラグも下ろす)。 */
		static void DetachSlot(UiTweenTrack& track) noexcept;

		dod::slot_map<UiTweenTrack> _tracks;
	};
}
