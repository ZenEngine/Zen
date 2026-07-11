#pragma once

#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/Layout/UiLayoutTypes.h>
#include <ZnUiCore/Signals/UiBindingScheduler.h>
#include <ZnUiCore/Signals/UiBindingScope.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>
#include <memory>

namespace zen::ui
{
	class IUiFontProvider;
	class UiDrawList;
	class UiShow;
	class UiWidget;

	/**
	* UIツリーのルート(1画面ぶんの所有者)。グローバル singleton にはしない
	* (複数ウィンドウ/エディタ複数ビューで UiRoot は複数になる)。
	*
	* - コンテンツのマウント境界スコープと binding スケジューラを所有する。
	* - SetContent はツリー全体の張り替え(画面遷移用)。ビルド関数はマウントごとに1回だけ
	*   実行される設計なので、連続フレームでの SetContent はデバッグビルドで assert する
	*   (「宣言層を毎フレーム再実行している」誤用の検出)。
	* - フレーム順序(所有者=UiSystem が呼ぶ): BeginFrame → (ゲームが Set) →
	*   GetScheduler().Flush() → UpdateLayout() → paint(M3)。
	*/
	class ZNUICORE_API UiRoot final
	{
	public:
		UiRoot() = default;
		~UiRoot();

		UiRoot(const UiRoot&) = delete;
		UiRoot& operator=(const UiRoot&) = delete;

		//--- 環境

		void SetFontProvider(IUiFontProvider* provider) noexcept { _fontProvider = provider; }
		[[nodiscard]] IUiFontProvider* GetFontProvider() const noexcept { return _fontProvider; }

		//--- コンテンツ

		void SetContent(std::unique_ptr<UiWidget> content);
		[[nodiscard]] UiWidget* GetContent() const noexcept { return _content.get(); }

		//--- フレーム駆動

		void BeginFrame() noexcept { ++_frameNumber; }

		/** ビューポート(論理px)。変更でレイアウトを無効化する。 */
		void SetViewportSize(Vector2f size);
		[[nodiscard]] Vector2f GetViewportSize() const noexcept { return _viewportSize; }

		/** dirty な場合のみ measure + arrange(定常フレームは即 return)。 */
		void UpdateLayout();

		/** 稼働中の遷移を前進させ、退場フェードが終わった UiShow の遅延 unmount を確定する。 */
		void TickAnimations(float deltaSeconds);

		//--- UiShow の退場フェード(完了時に遅延 unmount する)

		void RequestDeferredHide(UiShow& show);
		void CancelDeferredHide(UiShow& show) noexcept;

		[[nodiscard]] UiBindingScheduler& GetScheduler() noexcept { return _scheduler; }
		[[nodiscard]] UiAnimationClock& GetAnimationClock() noexcept { return _animationClock; }
		[[nodiscard]] UiInputDispatcher& GetInputDispatcher() noexcept { return _inputDispatcher; }

		/** UiWidget::Unmount から: hover / capture / focus のぶら下がり参照を断つ。 */
		void NotifyWidgetUnmounted(UiWidget& widget) noexcept { _inputDispatcher.OnWidgetUnmounted(widget); }

		/**
		* 再描画要求があるフレームだけ全再記録する(容量は保持=再記録もヒープアロケゼロ)。
		* false を返したフレームは前回の drawList をそのまま描画側が再利用する。
		*/
		bool PaintIfNeeded(UiDrawList& drawList);

		//--- 再描画要求(paint 統合が消費する)

		void RequestRepaint() noexcept { _repaintRequested = true; }
		[[nodiscard]] bool ConsumeRepaintRequest() noexcept
		{
			const bool requested{ _repaintRequested };
			_repaintRequested = false;
			return requested;
		}

	private:
		static constexpr uint64_t kNoFrame{ static_cast<uint64_t>(-1) };

		std::unique_ptr<UiWidget> _content;
		UiBindingScope _contentScope;
		UiBindingScheduler _scheduler;
		UiAnimationClock _animationClock;
		UiInputDispatcher _inputDispatcher{ *this };
		TArray<UiShow*> _pendingHides;	// 退場フェード中の UiShow(非所有。unmount/再表示で自己解除)
		IUiFontProvider* _fontProvider{ nullptr };
		Vector2f _viewportSize{};
		uint64_t _frameNumber{ 0 };
		uint64_t _lastSetContentFrame{ kNoFrame };
		bool _repaintRequested{ true };
		bool _viewportDirty{ true };
	};
}
