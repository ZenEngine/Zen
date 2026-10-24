#pragma once

#include <ZnUiCore/Widgets/UiListView.h>

namespace zen::ui
{
	/** ツリーノードの識別子(アプリ側の任意の 64bit。0 = ルート=不可視)。 */
	using UiTreeNodeId = uint64_t;
	inline constexpr UiTreeNodeId kUiTreeRoot{ 0 };

	/** ツリーの読み取りアダプタ(データはアプリ側。展開状態はツリーが持つ)。 */
	struct UiTreeAdapter final
	{
		TDelegate<std::size_t(UiTreeNodeId)> childCount{};
		TDelegate<UiTreeNodeId(UiTreeNodeId, std::size_t)> child{};
		TDelegate<std::unique_ptr<UiWidget>(UiTreeNodeId)> buildRow{};
	};

	class UiTreeView;

	/** 展開/折りたたみの矢印(行の左端)。 */
	ZNCLASS()
	class ZNUICORE_API UiTreeExpander final : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		UiTreeExpander();
		void SetNode(const UiTreeNodeId node, const bool expanded) noexcept { _node = node; _expanded = expanded; }

	protected:
		[[nodiscard]] Vector2f MeasureContent(const UiConstraints& constraints) override;
		void PaintContent(UiPaintContext& context) override;
		[[nodiscard]] bool OnPointerEvent(const UiPointerEvent& event) override;

	private:
		[[nodiscard]] UiTreeView* Owner() const noexcept;

		UiTreeNodeId _node{ kUiTreeRoot };
		bool _expanded{ false };
	};

	/**
	* ツリービュー = 展開済みノードを平坦化した仮想リスト(行 = インデント + 矢印 + アダプタの行)。
	*
	* - 展開状態はノード id で保持(Rebuild で平坦化し直す。データ変更時も Rebuild)。
	* - キーボード: ← 折りたたみ(既に閉じていれば親へ)、→ 展開(既に開いていれば最初の子へ)。他は UiListView。
	* - 選択は行インデックス(UiListView の選択モデル)。GetNodeAt / FindRowOf で id と相互変換。
	*/
	ZNCLASS()
	class ZNUICORE_API UiTreeView final : public UiListView
	{
		ZEN_REFLECT_BODY()
	public:
		UiTreeView();

		void SetAdapter(UiTreeAdapter&& adapter);
		void SetIndent(float indent);

		/** データ/展開状態の変更後に呼ぶ(平坦化し直し、行数を更新)。 */
		void Rebuild();
		void SetExpanded(UiTreeNodeId node, bool expanded);
		void ToggleExpanded(UiTreeNodeId node);
		[[nodiscard]] bool IsExpanded(UiTreeNodeId node) const noexcept;
		void ExpandAll();
		void CollapseAll();

		[[nodiscard]] UiTreeNodeId GetNodeAt(std::size_t row) const noexcept;
		[[nodiscard]] std::size_t GetDepthAt(std::size_t row) const noexcept;
		[[nodiscard]] std::size_t FindRowOf(UiTreeNodeId node) const noexcept;
		/** 行の親行(無ければ npos)。 */
		[[nodiscard]] std::size_t GetParentRow(std::size_t row) const noexcept;

		[[nodiscard]] bool OnKeyEvent(const UiKeyEvent& event) override;

	protected:
		[[nodiscard]] std::unique_ptr<UiWidget> CreateRowContent(std::size_t index) override;

	private:
		struct FlatRow final
		{
			UiTreeNodeId node{ kUiTreeRoot };
			std::size_t depth{ 0 };
			std::size_t parentRow{ UiSelectionModel::npos };
			bool hasChildren{ false };
		};

		void Flatten(UiTreeNodeId parent, std::size_t depth, std::size_t parentRow);
		void ExpandRecursive(UiTreeNodeId node);

		UiTreeAdapter _adapter{};
		TArray<FlatRow> _flat;
		TArray<UiTreeNodeId> _expanded;
		ZNPROPERTY()
		float _indent{ 16.0f };
	};
}
