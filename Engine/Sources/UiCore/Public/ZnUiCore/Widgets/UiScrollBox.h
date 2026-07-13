#pragma once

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
	* - スクロールバーは表示のみ(ドラッグ操作は後続)。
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
		[[nodiscard]] float GetScrollOffset() const noexcept { return _scrollOffset.AsFloat(); }
		[[nodiscard]] float GetTargetScrollOffset() const noexcept { return _scrollOffset.TargetFloat(); }
		[[nodiscard]] float GetMaxScrollOffset() const noexcept;

		/** ホイール1ノッチのスクロール量(論理px)。 */
		void SetWheelStep(const float step) noexcept { _wheelStep = step; }

		[[nodiscard]] Span<const std::unique_ptr<UiWidget>> GetChildren() const noexcept override
		{
			return _child != nullptr
				? Span<const std::unique_ptr<UiWidget>>{ &_child, 1 }
				: Span<const std::unique_ptr<UiWidget>>{};
		}

		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintPostChildren(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		std::unique_ptr<UiWidget> _child;
		UiAnimatedValue _scrollOffset{ 1 };
		float _contentLength{ 0.0f };

		ZNPROPERTY()
		float _wheelStep{ 60.0f };
	};
}
