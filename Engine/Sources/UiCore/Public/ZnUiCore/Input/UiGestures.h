#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiWidget;

	/**
	* ジェスチャ認識器の基底(保持型ステートマシン)。
	*
	* ウィジェットが所有し、配送されたポインタイベント(OnPointer)と時間(Tick。押下中の
	* ウィジェットに対して毎フレーム)から高水準ジェスチャを発火する。連打ガード・長押し・
	* リピートのような時間依存の要件は、宣言的な再構築では表現できないためここが担う。
	*/
	class ZNUICORE_API UiGestureRecognizer
	{
	public:
		virtual ~UiGestureRecognizer() = default;

		/** 戻り値 = このイベントに反応したか(バブリング停止の判定材料)。 */
		virtual bool OnPointer(UiWidget& owner, const UiPointerEvent& event) = 0;

		/** 押下追跡中(pointer capture 中)に毎フレーム呼ばれる。 */
		virtual void Tick(UiWidget& owner, float deltaSeconds);

		/** 追跡の中断(キャプチャ喪失・ウィジェット非表示など)。 */
		virtual void OnCancel();
	};

	/** クリック(Down→領域内でUp)。multiClickGuardSeconds で連打を無視できる。 */
	class ZNUICORE_API UiClickGesture final : public UiGestureRecognizer
	{
	public:
		TDelegate<void()> onClick{};
		float multiClickGuardSeconds{ 0.0f };

		bool OnPointer(UiWidget& owner, const UiPointerEvent& event) override;
		void Tick(UiWidget& owner, float deltaSeconds) override;
		void OnCancel() override;

		[[nodiscard]] bool IsPressed() const noexcept { return _pressed; }

		/** 連打ガードを尊重して発火する(ナビの Accept 等、ポインタ以外の経路から)。 */
		void TryFire();

	private:
		bool _pressed{ false };
		float _sinceLastFire{ 1.0e9f };
	};

	/** 長押し(移動閾値内で thresholdSeconds 押し続けると1回発火)。 */
	class ZNUICORE_API UiLongPressGesture final : public UiGestureRecognizer
	{
	public:
		TDelegate<void()> onLongPress{};
		float thresholdSeconds{ 0.5f };
		float moveTolerance{ 8.0f };

		bool OnPointer(UiWidget& owner, const UiPointerEvent& event) override;
		void Tick(UiWidget& owner, float deltaSeconds) override;
		void OnCancel() override;

	private:
		Vector2f _pressPosition{};
		float _heldSeconds{ 0.0f };
		bool _tracking{ false };
		bool _fired{ false };
	};

	/** 押下リピート(押下で即発火→initialDelay 後、interval ごとに発火)。 */
	class ZNUICORE_API UiRepeatGesture final : public UiGestureRecognizer
	{
	public:
		TDelegate<void()> onRepeat{};
		float initialDelaySeconds{ 0.4f };
		float intervalSeconds{ 0.1f };

		bool OnPointer(UiWidget& owner, const UiPointerEvent& event) override;
		void Tick(UiWidget& owner, float deltaSeconds) override;
		void OnCancel() override;

	private:
		float _heldSeconds{ 0.0f };
		float _nextFireAt{ 0.0f };
		bool _tracking{ false };
	};

	/** ドラッグ(移動閾値超えで開始。クリックとは排他=開始後クリックは成立しない前提で併用する)。 */
	class ZNUICORE_API UiDragGesture final : public UiGestureRecognizer
	{
	public:
		TDelegate<void(Vector2f)> onDragStart{};	// 引数=ポインタ位置
		TDelegate<void(Vector2f)> onDragMove{};
		TDelegate<void(Vector2f)> onDragEnd{};
		float startThreshold{ 4.0f };

		bool OnPointer(UiWidget& owner, const UiPointerEvent& event) override;
		void OnCancel() override;

		[[nodiscard]] bool IsDragging() const noexcept { return _dragging; }

	private:
		Vector2f _pressPosition{};
		bool _tracking{ false };
		bool _dragging{ false };
	};
}
