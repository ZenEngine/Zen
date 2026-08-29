#pragma once

#include <ZnUiCore/Widgets/UiScrollBar.h>
#include <ZnUiCore/Widgets/UiWidget.h>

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
	*/
	ZNCLASS()
	class ZNUICORE_API UiScrollBox final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		static constexpr UiPropertyId kScrollOffsetProperty{ 1 };

		UiScrollBox();

		/** 子を設定する(ビルド時専用)。 */
		void SetChild(std::unique_ptr<UiWidget> child);
		[[nodiscard]] bool AcceptsChildren() const noexcept override { return true; }
		void AddChildFromData(std::unique_ptr<UiWidget> child) override { SetChild(std::move(child)); }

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

		[[nodiscard]] Span<const std::unique_ptr<UiWidget>> GetChildren() const noexcept override
		{
			// [0]=コンテンツ(あれば), 末尾=スクロールバー(後の兄弟ほど手前=バーが上)。
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}

		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiWidget* Content() const noexcept { return _children.Num() > 1 ? _children[0].get() : nullptr; }

		TArray<std::unique_ptr<UiWidget>> _children;	// content?, scrollBar
		UiScrollBar* _scrollBar{ nullptr };
		UiAnimatedValue _scrollOffset{ 1 };
		float _contentLength{ 0.0f };

		ZNPROPERTY()
		float _wheelStep{ 60.0f };
	};
}
