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
		// 子の数の上限はマークアップの読み込み・エディタと同じ(DSL だけ抜けられる経路を作らない)。
		ZEN_ASSERT_MSG(_children.Num() < GetMaxDataChildren(), u8"この型が受け取れる子の数を超えている(GetMaxDataChildren)");
		SetParent(*child, this);
		return *_children.Emplace(std::move(child));
	}
}
