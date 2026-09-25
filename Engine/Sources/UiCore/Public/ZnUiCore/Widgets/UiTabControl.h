#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Text/UiCachedText.h>
#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	class UiTabControl;

	struct UiTabStyle final
	{
		LinearColor strip{ LinearColor::FromSrgb(0.10f, 0.11f, 0.13f, 1.0f) };
		LinearColor header{ LinearColor::FromSrgb(0.14f, 0.15f, 0.18f, 1.0f) };
		LinearColor headerHovered{ LinearColor::FromSrgb(0.20f, 0.22f, 0.27f, 1.0f) };
		LinearColor headerSelected{ LinearColor::FromSrgb(0.22f, 0.24f, 0.29f, 1.0f) };
		LinearColor text{ LinearColor::FromSrgb(0.85f, 0.87f, 0.92f, 1.0f) };
		LinearColor textSelected{ LinearColor{ 1.0f, 1.0f, 1.0f, 1.0f } };
		LinearColor accent{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		LinearColor close{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.5f) };
		LinearColor closeHovered{ LinearColor::FromSrgb(1.0f, 0.4f, 0.4f, 1.0f) };
		float fontSize{ 14.0f };
		float headerHeight{ 28.0f };
		float headerPadding{ 12.0f };
		float headerMinWidth{ 60.0f };
		float headerMaxWidth{ 200.0f };
		float closeSize{ 14.0f };
		float cornerRadius{ 4.0f };
	};

	/** タブ見出し 1 つ(ラベル + 閉じる)。ドラッグで並べ替え。 */
	ZNCLASS()
	class ZNUICORE_API UiTabHeader final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiTabHeader();

		void SetTitle(StringView title);
		[[nodiscard]] StringView GetTitle() const noexcept { return _title.text.ToView(); }
		void SetClosable(bool closable);
		[[nodiscard]] bool IsClosable() const noexcept { return _closable; }
		void SetStyle(const UiTabStyle& style);
		void SetSelected(bool selected);
		[[nodiscard]] bool IsSelected() const noexcept { return _selected; }

		[[nodiscard]] UiRect GetCloseRect() const noexcept;

		void OnPointerEnter() override;
		void OnPointerLeave() override;
		void OnNavAccept() override;
		void OnFocusChanged(bool focused) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiTabControl* Owner() const noexcept;

		UiCachedText _title;
		UiTabStyle _style{};
		Vector2f _pressPosition{};
		ZNPROPERTY()
		bool _closable{ true };
		bool _selected{ false };
		bool _hovered{ false };
		bool _closeHovered{ false };
		bool _pressed{ false };
		bool _pressedOnClose{ false };
		bool _dragging{ false };
		bool _focused{ false };
	};

	/** タブ見出しの帯(横並び。収まらない分はオーバーフローボタン=メニュー)。 */
	ZNCLASS()
	class ZNUICORE_API UiTabStrip final : public UiPanel
	{
		ZEN_REFLECT_BODY()
	public:
		UiTabStrip();

		void SetStyle(const UiTabStyle& style);
		/** 表示しきれなかった見出しの数(オーバーフロー)。 */
		[[nodiscard]] std::size_t GetOverflowCount() const noexcept { return _overflowCount; }
		[[nodiscard]] UiRect GetOverflowButtonRect() const noexcept { return _overflowButton; }
		/** 並べ替え: index の見出しを toIndex へ(UiTabControl が呼ぶ)。 */
		void MoveHeader(std::size_t index, std::size_t toIndex);
		/** ドラッグ中の見出しを x 位置へ寄せて、越えた隣と入れ替えるべきインデックスを返す(無ければ npos)。 */
		[[nodiscard]] std::size_t FindSwapTarget(std::size_t index, float x) const noexcept;
		static constexpr std::size_t npos{ static_cast<std::size_t>(-1) };

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintContent(UiPaintContext& context) override;
		void PaintPostChildren(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiTabControl* Owner() const noexcept;

		UiTabStyle _style{};
		UiRect _overflowButton{};
		std::size_t _overflowCount{ 0 };
	};

	/**
	* タブコントロール(見出し帯 + ページ)。選択中のページだけがレイアウト/描画/ヒットの対象。
	*
	* - AddTab(title, content) でページを追加。閉じるボタンは OnCloseRequested(index) を出すだけ
	*   (実際に閉じる=RemoveTab は所有者の判断。未束縛なら既定で閉じる)。
	* - 見出しのドラッグで並べ替え(ページも一緒に動く)。OnReordered(from, to)。
	* - 見出しが収まらないときは右端の "▾" でメニューを出し、そこから選ぶ。
	* - 子: [0]=UiTabStrip、[1..]=ページ(追加順=見出し順)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiTabControl final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiTabControl();

		std::size_t AddTab(StringView title, std::unique_ptr<UiWidget> content, bool closable = true);
		void RemoveTab(std::size_t index);
		void MoveTab(std::size_t from, std::size_t to);
		[[nodiscard]] std::size_t GetTabCount() const noexcept { return _children.Num() > 0 ? _children.Num() - 1 : 0; }
		[[nodiscard]] UiWidget* GetTabContent(std::size_t index) const noexcept;
		[[nodiscard]] UiTabHeader* GetTabHeader(std::size_t index) const noexcept;
		[[nodiscard]] UiTabStrip& GetStrip() const noexcept { return *_strip; }

		void SelectTab(std::size_t index);
		[[nodiscard]] std::size_t GetSelectedIndex() const noexcept { return _selected; }
		[[nodiscard]] std::size_t IndexOfHeader(const UiTabHeader& header) const noexcept;

		void SetStyle(const UiTabStyle& style);
		[[nodiscard]] const UiTabStyle& GetStyle() const noexcept { return _style; }
		void SetOnSelectionChanged(TDelegate<void(std::size_t)>&& callback) { _onSelectionChanged = std::move(callback); }
		void SetOnCloseRequested(TDelegate<void(std::size_t)>&& callback) { _onCloseRequested = std::move(callback); }
		void SetOnReordered(TDelegate<void(std::size_t, std::size_t)>&& callback) { _onReordered = std::move(callback); }

		/** 見出しからの操作(閉じる要求 / 選択 / ドラッグ並べ替え)。 */
		void RequestClose(std::size_t index);
		/** オーバーフローメニューを開く(帯の "▾" から)。 */
		void OpenOverflowMenu(const UiRect& anchor);

		[[nodiscard]] bool AcceptsChildren() const noexcept override { return true; }
		void AddChildFromData(std::unique_ptr<UiWidget> child) override;
		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}
		/** データの子 = ページ(見出し帯 [0] は内部部品)。 */
		[[nodiscard]] UiChildList GetDataChildren() const noexcept override
		{
			return _children.Num() > 1
				? Span<const std::unique_ptr<UiWidget>>{ _children.GetData() + 1, _children.Num() - 1 }
				: Span<const std::unique_ptr<UiWidget>>{};
		}
		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }
		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintContent(UiPaintContext& context) override;

	private:
		void ApplySelection();

		TArray<std::unique_ptr<UiWidget>> _children;	// [0]=strip, [1..]=pages
		UiTabStrip* _strip{ nullptr };
		UiTabStyle _style{};
		TDelegate<void(std::size_t)> _onSelectionChanged{};
		TDelegate<void(std::size_t)> _onCloseRequested{};
		TDelegate<void(std::size_t, std::size_t)> _onReordered{};
		std::size_t _selected{ 0 };
	};
}
