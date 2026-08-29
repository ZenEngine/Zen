#pragma once

#include <ZnCore/Containers/Array.h>
#include <ZnCore/Delegate/Delegate.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstddef>
#include <cstdint>

namespace zen::ui
{
	enum class UiSelectionMode : uint8_t
	{
		None,
		Single,
		Multi,	// Ctrl=トグル / Shift=範囲 / 素クリック=単一
	};

	/**
	* インデックスベースの選択モデル(ListView / TreeView / ComboBox が共有)。
	*
	* - current: キーボード操作の起点(フォーカス行)。anchor: Shift 範囲選択の起点。
	* - 変更は OnChanged で 1 回だけ通知(範囲選択でも)。UI 側はこれを見て再描画する。
	* - 項目の挿入/削除に合わせて OnItemsInserted / OnItemsRemoved でインデックスをずらす。
	*/
	class ZNUICORE_API UiSelectionModel final
	{
	public:
		static constexpr std::size_t npos{ static_cast<std::size_t>(-1) };

		void SetMode(UiSelectionMode mode);
		[[nodiscard]] UiSelectionMode GetMode() const noexcept { return _mode; }
		void SetItemCount(std::size_t count);	// 範囲外の選択を落とす
		[[nodiscard]] std::size_t GetItemCount() const noexcept { return _itemCount; }

		[[nodiscard]] bool IsSelected(std::size_t index) const noexcept;
		[[nodiscard]] std::size_t GetSelectedCount() const noexcept { return _selected.Num(); }
		/** 選択中インデックス(昇順)。 */
		[[nodiscard]] Span<const std::size_t> GetSelected() const noexcept { return Span<const std::size_t>{ _selected.GetData(), _selected.Num() }; }
		/** 最初の選択(無ければ npos)。単一選択の値取り出し用。 */
		[[nodiscard]] std::size_t GetPrimary() const noexcept { return _selected.IsEmpty() ? npos : _selected[0]; }
		[[nodiscard]] std::size_t GetCurrent() const noexcept { return _current; }
		[[nodiscard]] std::size_t GetAnchor() const noexcept { return _anchor; }

		/** 素クリック / 矢印: index だけを選択し current/anchor も動かす。 */
		void Select(std::size_t index);
		/** Ctrl+クリック: トグル(Multi のみ。Single では Select)。 */
		void Toggle(std::size_t index);
		/** Shift+クリック / Shift+矢印: anchor..index を選択(Multi のみ)。 */
		void SelectRangeFromAnchor(std::size_t index);
		/** 修飾キーから上 3 つを選ぶ(UI からの入口)。 */
		void Click(std::size_t index, bool ctrl, bool shift);
		void SelectAll();
		void Clear();
		/** current だけ動かす(選択は変えない。Ctrl+矢印)。 */
		void SetCurrent(std::size_t index);

		void OnItemsInserted(std::size_t index, std::size_t count);
		void OnItemsRemoved(std::size_t index, std::size_t count);

		void SetOnChanged(TDelegate<void()>&& callback) { _onChanged = std::move(callback); }

	private:
		void Notify();
		void Insert(std::size_t index);

		TArray<std::size_t> _selected;	// 昇順
		TDelegate<void()> _onChanged{};
		UiSelectionMode _mode{ UiSelectionMode::Single };
		std::size_t _itemCount{ 0 };
		std::size_t _current{ npos };
		std::size_t _anchor{ npos };
	};
}
