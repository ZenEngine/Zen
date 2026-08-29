#pragma once

#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	/**
	* 複数の子を所有するウィジェットの基底。
	*
	* AddChild はビルド(マウント前)専用。マウント後の構造変化は UiForEach / UiShow の
	* 制御フローウィジェット経由のみ、がフレームワークの規則(diff/reconcile は存在しない)。
	*/
	ZNCLASS()
	class ZNUICORE_API UiPanel : public UiWidget
	{
		ZEN_REFLECT_BODY()
	public:
		/** 子を追加する(ビルド時専用。マウント後は assert)。 */
		UiWidget& AddChild(std::unique_ptr<UiWidget> child);
		/** 子を外して破棄する(マウント中なら unmount してから)。タブの閉じる等、所有者が構造を変える用途。 */
		void RemoveChildAt(std::size_t index);

		[[nodiscard]] bool AcceptsChildren() const noexcept override { return true; }
		void AddChildFromData(std::unique_ptr<UiWidget> child) override { AddChild(std::move(child)); }

		[[nodiscard]] Span<const std::unique_ptr<UiWidget>> GetChildren() const noexcept override
		{
			return Span<const std::unique_ptr<UiWidget>>{ _children.GetData(), _children.Num() };
		}

	protected:
		TArray<std::unique_ptr<UiWidget>> _children;
	};
}
