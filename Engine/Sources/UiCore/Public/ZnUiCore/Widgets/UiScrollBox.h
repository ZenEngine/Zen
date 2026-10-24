#pragma once

#include <ZnUiCore/Widgets/UiContentWidget.h>
#include <ZnUiCore/Widgets/UiScrollBar.h>

namespace zen::ui
{
	/**
	* 縦スクロールコンテナ(単一子。中身は通常 VStack / ForEach)。
	*
	* - 子はクリップされる(描画・ヒットテスト共通。画面外の子は当たらない)。
	* - ホイールで scrollOffset を動かす(既定 0.12s の中断可能遷移=スムーススクロール)。
	*   自分はヒット対象(Visible)かつ WantsWheelInput なので、内側のボタン上のホイールも
	*   バブリングでここに届く。
	* - スクロールバーは内蔵の UiScrollBar(右端に重ねる。ドラッグ/トラッククリック可、収まれば自動非表示)。
	* - 中身の所有は UiContentWidget(構築時に一度だけ)。スクロールバーは内部部品として別に所有し、列挙でつなぐ。
	*/
	ZNCLASS()
	class ZNUICORE_API UiScrollBox final : public UiContentWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr UiPropertyId kScrollOffsetProperty{ 1 };

		UiScrollBox();

		/** 目標オフセット(0..max)。遷移宣言があれば現在値からブレンドする。 */
		void ScrollTo(float offset);
		/** 即時(バーのドラッグ用)。 */
		void ScrollToImmediate(float offset);
		[[nodiscard]] float GetScrollOffset() const noexcept { return _scrollOffset.AsFloat(); }
		[[nodiscard]] float GetTargetScrollOffset() const noexcept { return _scrollOffset.TargetFloat(); }
		[[nodiscard]] float GetMaxScrollOffset() const noexcept;

		/** ホイール1ノッチのスクロール量(論理px)。 */
		void SetWheelStep(const float step) noexcept { _wheelStep = step; }
		void SetScrollBarStyle(const UiScrollBarStyle& style);
		[[nodiscard]] UiScrollBar& GetScrollBar() noexcept { return *_scrollBar; }

		/** 中身(あれば)→ スクロールバー(後の兄弟ほど手前 = バーが上)。データの子は中身だけ(基底)。 */
		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return UiContentWidget::GetChildren().Then(UiChildList::Of(_scrollBarOwner));
		}

		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		std::unique_ptr<UiWidget> _scrollBarOwner;	// 内部部品(データの子ではない)
		UiScrollBar* _scrollBar{ nullptr };
		UiAnimatedValue _scrollOffset{ 1 };
		float _contentLength{ 0.0f };

		ZNPROPERTY()
		float _wheelStep{ 60.0f };
	};
}
