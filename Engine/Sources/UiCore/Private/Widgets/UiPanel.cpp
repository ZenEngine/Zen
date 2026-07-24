#include <ZnUiCore/Widgets/UiWidget.h>
#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Widgets/UiPanel.h>
#include <memory>
#include <utility>

namespace zen::ui
{
	UiWidget& UiPanel::AddChild(std::unique_ptr<UiWidget> child)
	{
		ZEN_ASSERT(child != nullptr);
		// マウント後の子追加は禁止(動的構造は UiForEach / UiShow 経由のみ)。
		ZEN_ASSERT(!IsMounted());
		SetParent(*child, this);
		return *_children.Emplace(std::move(child));
	}
}
