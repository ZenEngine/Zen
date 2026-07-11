#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui::UiHitTest
{
	UiWidget* Query(UiWidget& root, const Vector2f position)
	{
		if (!root.IsVisible())
		{
			return nullptr;
		}
		// 後の兄弟ほど手前(paint 順の逆に探索)。
		const Span<const std::unique_ptr<UiWidget>> children{ root.GetChildren() };
		for (std::size_t i{ children.size() }; i-- > 0;)
		{
			if (UiWidget* const hit{ Query(*children[i], position) })
			{
				return hit;
			}
		}
		if (root.IsHitTestVisible() && root.GetArrangedRect().Contains(position))
		{
			return &root;
		}
		return nullptr;
	}
}
