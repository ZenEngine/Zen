#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Widgets/UiPanel.h>

namespace zen::ui
{
	void UiPanel::RemoveChildAt(const std::size_t index)
	{
		if (index >= _children.Num())
		{
			return;
		}
		if (_children[index]->IsMounted())
		{
			_children[index]->Unmount();
		}
		_children.RemoveAt(index);
		InvalidateLayout();
	}

	UiWidget& UiPanel::AddChild(std::unique_ptr<UiWidget> child)
	{
		ZEN_ASSERT(child != nullptr);
		// マウント後の子追加は禁止(動的構造は UiForEach / UiShow 経由のみ)。
		ZEN_ASSERT(!IsMounted());
		SetParent(*child, this);
		return *_children.Emplace(std::move(child));
	}
}
