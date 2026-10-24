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
	*
	* キーボード: キー/文字/IME はフォーカス中のウィジェットへ配送し、未消費なら親へバブリング。
	* それでも未消費のキーはナビ(矢印/Enter/Space/Tab)へ変換する。同期段の消費判定は
	* 「フォーカス中の連鎖が WantsTextInput」または「フォーカスがありナビキー」。
	*
	* モーダル: PushModal した部分木だけがヒット/ナビの対象になる(スタック=最上位が有効)。
	* 1 つのモーダルは複数のルート(部分木)を持てる(AddModalRoot)。メニュー連鎖はこれで
	* 「親メニュー+サブメニュー」を 1 セッションとして扱い、どの段の項目もホバー/クリックできる。
	* 軽量モーダル(lightDismiss)は外側クリックと Escape で(最後に足したルートが)OnLightDismiss を
	* 受ける(閉じる=Pop は所有者の責務)。モーダル中は外側クリックも消費する(ゲームへ流さない)。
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

		/** キーイベントを積み、UI が消費すべきかを返す(同期判定。実配送は Dispatch)。 */
		bool QueueKeyEvent(const UiKeyEvent& event);
		/** 文字入力を積む。フォーカス中の連鎖が WantsTextInput のときだけ消費する。 */
		bool QueueTextInput(uint32_t codePoint);
		/** IME 未確定/確定を積む(消費判定は QueueTextInput と同じ)。 */
		bool QueueImeComposition(StringView text, std::size_t caret, bool isResult);

		/** フォーカス中の連鎖が文字入力/IME を受けるか(入力バックエンドが IME 有効化に使う)。 */
		[[nodiscard]] bool WantsTextInput() const noexcept;

		//--- モーダル

		/**
		* passThrough: モーダル中でもヒットを許す部分木(メニューバー: 開いている間に隣のタイトルへ
		* ホバー/クリックで切り替えるため)。そこへのクリックは外側クリック(dismiss)にならない。
		*/
		void PushModal(UiWidget& widget, bool lightDismiss, UiWidget* passThrough = nullptr);
		/** 最上位モーダルへルートを追加する(サブメニュー)。フォーカスはその部分木の先頭へ移り、Pop で戻る。 */
		void AddModalRoot(UiWidget& widget);
		/** widget がルートのモーダルから外す(最後のルートならモーダル自体が終わる)。 */
		void PopModal(UiWidget& widget);
		/** 最上位モーダルの最後のルート(サブメニュー連鎖なら最深)。 */
		[[nodiscard]] UiWidget* GetTopModal() const noexcept;
		/** ナビ/Tab の範囲(最上位モーダルのうちフォーカスを含むルート、無ければ最前面レイヤー)。 */
		[[nodiscard]] UiWidget* GetNavigationRoot() const noexcept;

		/**
		* OS ファイル D&D(同期。OS のドラッグループから呼ばれ、戻り値でカーソル表示が決まる)。
		* Enter/Over: ヒット先から親へ、最初に true を返したウィジェットを受け入れ先として記憶し、
		* 以後の Over はそこへ直接届く(外れたら Leave を送って再探索)。Drop: 受け入れ先へ。
		*/
		bool DispatchFileDrag(const UiFileDragEvent& event);
		[[nodiscard]] UiWidget* GetFileDragTarget() const noexcept { return _fileDragTarget; }

		/** 位置に対する表示カーソル(キャプチャ中はキャプチャ元、それ以外はヒット先)。 */
		[[nodiscard]] CursorShape QueryCursorShape(Vector2f position) const;

		//--- 配送段(FrameBegin)

		void Dispatch(float deltaSeconds);

		//--- 状態

		[[nodiscard]] UiFocusManager& GetFocusManager() noexcept { return _focus; }
		[[nodiscard]] UiWidget* GetPointerCapture() const noexcept { return _pointerCapture; }
		[[nodiscard]] UiWidget* GetHovered() const noexcept { return _hovered; }
		/** 直近に配送したポインタ位置(ツールチップの表示位置に使う)。 */
		[[nodiscard]] Vector2f GetLastPointerPosition() const noexcept { return _lastPointerPosition; }
		/** ポインタ押下のたびに進む(ツールチップ/ポップアップが「押下で閉じる」判定に使う)。 */
		[[nodiscard]] uint32_t GetPointerDownSerial() const noexcept { return _pointerDownSerial; }

		/** 明示キャプチャ(ドラッグ開始等。通常は Down→Up の自動キャプチャで足りる)。 */
		void SetPointerCapture(UiWidget& widget) noexcept;
		void ReleasePointerCapture(UiWidget& widget) noexcept;

		/** unmount するウィジェットへの参照(hover/capture/focus)を断つ(UiWidget::Unmount が呼ぶ)。 */
		void OnWidgetUnmounted(UiWidget& widget) noexcept;

	private:
		enum class QueuedKind : uint8_t
		{
			Pointer,
			Nav,
			Key,
			Text,
			Ime,
		};

		struct QueuedEvent final
		{
			QueuedKind kind{ QueuedKind::Pointer };
			UiPointerEvent pointer{};
			UiNavAction nav{ UiNavAction::Accept };
			UiKeyEvent key{};
			UiTextInputEvent text{};
			UiImeCompositionEvent ime{};
		};

		struct ModalRoot final
		{
			UiWidget* widget{ nullptr };
			UiWidgetHandle previousFocus{};
		};

		struct ModalEntry final
		{
			TArray<ModalRoot> roots;	// 追加順(後ほど手前)
			UiWidgetHandle passThrough{};
			bool lightDismiss{ false };
		};

		void DispatchPointer(const UiPointerEvent& event);
		void DispatchKey(const UiKeyEvent& event);
		void UpdateHover(UiWidget* hovered);
		[[nodiscard]] UiWidget* HitTestContent(Vector2f position) const;
		[[nodiscard]] static bool IsNavigationKey(Key key) noexcept;

		UiRoot* _root;
		UiFocusManager _focus{};
		TArray<QueuedEvent> _queue;
		TArray<ModalEntry> _modals;
		UiWidget* _pointerCapture{ nullptr };
		UiWidget* _hovered{ nullptr };
		UiWidget* _fileDragTarget{ nullptr };
		Vector2f _lastPointerPosition{};
		uint32_t _pointerDownSerial{ 0 };
		bool _syncPressTracking{ false };	// 同期段の「押下追跡中」(Down消費〜Up)
	};
}
