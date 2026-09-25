#pragma once

#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/Model/UiSelectionModel.h>
#include <ZnUiCore/Signals/UiLifetimeScope.h>
#include <ZnUiCore/Widgets/UiOverlay.h>
#include <ZnUiCore/Widgets/UiScrollBar.h>

#include <memory>

namespace zen::ui
{
	class UiListView;

	/** 行ウィジェットの工場(index → 行の中身)。可視範囲に入るたびに呼ばれる(仮想化)。 */
	using UiRowFactory = TDelegate<std::unique_ptr<UiWidget>(std::size_t)>;

	struct UiListStyle final
	{
		LinearColor background{ LinearColor::FromSrgb(0.09f, 0.10f, 0.12f, 1.0f) };
		LinearColor border{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.12f) };
		LinearColor rowHovered{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.06f) };
		LinearColor rowSelected{ LinearColor::FromSrgb(0.25f, 0.45f, 0.75f, 0.65f) };
		LinearColor rowSelectedInactive{ LinearColor::FromSrgb(1.0f, 1.0f, 1.0f, 0.14f) };
		LinearColor currentBorder{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 0.9f) };
		LinearColor focusBorder{ LinearColor::FromSrgb(0.55f, 0.85f, 1.0f, 1.0f) };
		float rowHeight{ 26.0f };
		float cornerRadius{ 4.0f };
		std::size_t defaultVisibleRows{ 8 };	// 望む高さ(親が無制限のとき)
	};

	/** 仮想化リストの 1 行(中身は工場が作る。選択/ホバー/カレントの描画とクリックの翻訳)。 */
	ZNCLASS()
	class ZNUICORE_API UiListRow final : public UiOverlay
	{
		ZEN_REFLECT_BODY()
	public:
		UiListRow();

		void SetIndex(const std::size_t index) noexcept { _index = index; }
		[[nodiscard]] std::size_t GetIndex() const noexcept { return _index; }

		void OnPointerEnter() override;
		void OnPointerLeave() override;

	protected:
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiListView* Owner() const noexcept;

		std::size_t _index{ 0 };
		bool _hovered{ false };
	};

	/**
	* 仮想化リスト(固定行高)。可視範囲の行だけを工場で生成・マウントし、外れた行は破棄する。
	*
	* - データはウィジェットの外(count と工場だけを知る)。内容が変わったら Refresh()。
	* - 選択は UiSelectionModel(Single/Multi。Ctrl/Shift クリック、Shift+矢印、Ctrl+A)。
	* - キーボード: ↑↓ Home End PageUp/Down(current を動かす)、Space=トグル、Enter=OnActivated。
	* - マウス: クリック=選択(OnItemClicked)、ダブルクリック=OnActivated、ホイール=3 行。
	* - 派生(UiTreeView)は CreateRowContent を差し替えて行の見た目を変える。
	*/
	ZNCLASS()
	class ZNUICORE_API UiListView : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiListView();
		~UiListView() override;

		void SetItemCount(std::size_t count);
		[[nodiscard]] std::size_t GetItemCount() const noexcept { return _itemCount; }
		void SetRowFactory(UiRowFactory&& factory) { _factory = std::move(factory); }
		void SetRowHeight(float height);
		[[nodiscard]] float GetRowHeight() const noexcept { return _style.rowHeight; }
		void SetStyle(const UiListStyle& style);
		[[nodiscard]] const UiListStyle& GetStyle() const noexcept { return _style; }

		[[nodiscard]] UiSelectionModel& GetSelection() noexcept { return _selection; }
		[[nodiscard]] const UiSelectionModel& GetSelection() const noexcept { return _selection; }
		void SetSelectionMode(const UiSelectionMode mode) { _selection.SetMode(mode); }

		void SetOnSelectionChanged(TDelegate<void()>&& callback) { _onSelectionChanged = std::move(callback); }
		/** 行のクリック(Up)。選択変更とは別に「決定」に使える(コンボボックス)。 */
		void SetOnItemClicked(TDelegate<void(std::size_t)>&& callback) { _onItemClicked = std::move(callback); }
		/** ダブルクリック / Enter。 */
		void SetOnActivated(TDelegate<void(std::size_t)>&& callback) { _onActivated = std::move(callback); }

		/** 内容が変わった: 可視行を作り直す。 */
		void Refresh();
		void ScrollToItem(std::size_t index);
		void EnsureVisible(std::size_t index);
		[[nodiscard]] float GetScrollOffset() const noexcept { return _scrollOffset; }
		void SetScrollOffset(float offset);
		[[nodiscard]] float GetMaxScrollOffset() const noexcept;
		[[nodiscard]] std::size_t GetFirstVisibleIndex() const noexcept;
		/** 可視(マウント中)の行。無ければ nullptr。 */
		[[nodiscard]] UiListRow* FindRow(std::size_t index) const noexcept;
		[[nodiscard]] std::size_t GetMountedRowCount() const noexcept { return _rows.Num(); }
		[[nodiscard]] bool IsFocused() const noexcept { return _focused; }

		//--- 行から
		void OnRowPressed(std::size_t index, const UiPointerEvent& event);
		void OnRowReleased(std::size_t index, const UiPointerEvent& event);

		//--- UiWidget
		[[nodiscard]] UiChildList GetChildren() const noexcept override
		{
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}
		[[nodiscard]] bool ClipsChildren() const noexcept override { return true; }
		[[nodiscard]] bool WantsKeyboard() const noexcept override { return true; }
		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;
		void OnFocusChanged(bool focused) override;
		void OnFocusedTick(float deltaSeconds) override;
		void OnNavAccept() override;

	protected:
		/** 行の中身を作る(既定は工場)。派生が上書きして装飾する。 */
		[[nodiscard]] virtual std::unique_ptr<UiWidget> CreateRowContent(std::size_t index);

		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void ArrangeContent(const UiRect& finalRect) override;
		void PaintContent(UiPaintContext& context) override;
		void PaintPostChildren(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;
		void MountChildren(UiRoot& root, UiMountScope& scope) override;
		void UnmountChildren() override;

		/** 選択変更時(派生用フック)。 */
		virtual void OnSelectionModelChanged();

	private:
		struct RowEntry final
		{
			std::size_t index{ 0 };
			UiMountScope scope{};
		};

		void ReconcileRows(const UiRect& finalRect);
		void RemoveRowAt(std::size_t slot);
		void MoveCurrent(std::size_t index, bool shift, bool ctrl);
		[[nodiscard]] std::size_t VisibleRowCapacity() const noexcept;

		// _children = [行...(mount 順), scrollBar] / _rows[i] は _children[i] と対応。
		TArray<std::unique_ptr<UiWidget>> _children;
		TArray<std::unique_ptr<RowEntry>> _rows;
		UiScrollBar* _bar{ nullptr };
		UiSelectionModel _selection;
		UiListStyle _style{};
		UiRowFactory _factory{};
		TDelegate<void()> _onSelectionChanged{};
		TDelegate<void(std::size_t)> _onItemClicked{};
		TDelegate<void(std::size_t)> _onActivated{};
		std::size_t _itemCount{ 0 };
		float _scrollOffset{ 0.0f };
		float _sinceLastPress{ 1.0e9f };
		std::size_t _lastPressedIndex{ UiSelectionModel::npos };
		bool _focused{ false };
		bool _refreshRequested{ false };
	};
}
