#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnUiCore/Input/UiEvents.h>
#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/UiCoreApi.h>

namespace zen::ui
{
	class UiRoot;
	class UiWidget;

	/**
	* UI入力の2段構え配送(UiRoot が1個持つ)。
	*
	* 1. 同期段(入力バックエンド=InputRouter listener から): ヒット/キャプチャ判定だけ行って
	*    「UIが消費するか」を即答し、イベントはキューへ積む(InputReply は同期契約のため)。
	* 2. 配送段(FrameBegin): キューを放流してウィジェットへ配送し、hover / pointer capture /
	*    focus を更新、追跡中ジェスチャの時間を進める。UI状態の変化が Update 位相より前に
	*    確定する(位相契約)。
	*
	* pointer capture: Down を受けたウィジェットが Up まで全ポインタイベントを独占する。
	*/
	class ZNUICORE_API UiInputDispatcher final
	{
	public:
		explicit UiInputDispatcher(UiRoot& root) noexcept
			: _root{ &root }
		{
		}

		UiInputDispatcher(const UiInputDispatcher&) = delete;
		UiInputDispatcher& operator=(const UiInputDispatcher&) = delete;

		//--- 同期段

		/** イベントを積み、UIが消費すべきかを返す(Down=ヒットあり / Move・Up=押下追跡中)。 */
		bool QueuePointerEvent(const UiPointerEvent& event);

		/** ナビ操作を積む(消費判定は呼び側=フォーカスの有無等)。 */
		void QueueNavAction(UiNavAction action);

		//--- 配送段(FrameBegin)

		void Dispatch(float deltaSeconds);

		//--- 状態

		[[nodiscard]] UiFocusManager& GetFocusManager() noexcept { return _focus; }
		[[nodiscard]] UiWidget* GetPointerCapture() const noexcept { return _pointerCapture; }
		[[nodiscard]] UiWidget* GetHovered() const noexcept { return _hovered; }

		/** 明示キャプチャ(ドラッグ開始等。通常は Down→Up の自動キャプチャで足りる)。 */
		void SetPointerCapture(UiWidget& widget) noexcept;
		void ReleasePointerCapture(UiWidget& widget) noexcept;

		/** unmount するウィジェットへの参照(hover/capture/focus)を断つ(UiWidget::Unmount が呼ぶ)。 */
		void OnWidgetUnmounted(UiWidget& widget) noexcept;

	private:
		struct QueuedEvent final
		{
			UiPointerEvent pointer{};
			UiNavAction nav{ UiNavAction::Accept };
			bool isNav{ false };
		};

		void DispatchPointer(const UiPointerEvent& event);
		void UpdateHover(UiWidget* hovered);
		[[nodiscard]] UiWidget* HitTestContent(Vector2f position) const;

		UiRoot* _root;
		UiFocusManager _focus{};
		TArray<QueuedEvent> _queue;
		UiWidget* _pointerCapture{ nullptr };
		UiWidget* _hovered{ nullptr };
		bool _syncPressTracking{ false };	// 同期段の「押下追跡中」(Down消費〜Up)
	};
}
