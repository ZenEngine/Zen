#include <ZnCore/Math/Vector2.h>
#include <ZnCore/Containers/Span.h>
#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Widgets/UiWidget.h>
#include <memory>
#include <cstddef>

namespace zen::ui::UiHitTest
{
	UiWidget* Query(UiWidget& root, const Vector2f position)
	{
		// HitTestInvisible / Hidden / Collapsed はサブツリーごと透過。
		if (root.IsHitTestTransparentSubtree())
		{
			return nullptr;
		}
		// クリップするコンテナ(ScrollBox 等)は、矩形外なら子を判定しない
		// (スクロールで画面外に出た子が当たり続けるのを防ぐ)。
		const bool childrenReachable{ !root.ClipsChildren() || root.GetArrangedRect().Contains(position) };
		if (childrenReachable)
		{
			// 後の兄弟ほど手前(paint 順の逆に探索)。SelfHitTestInvisible は子だけ判定する。
			const Span<const std::unique_ptr<UiWidget>> children{ root.GetChildren() };
			for (std::size_t i{ children.size() }; i-- > 0;)
			{
				if (UiWidget* const hit{ Query(*children[i], position) })
				{
					return hit;
				}
			}
		}
		if (root.IsHitTestable() && root.GetArrangedRect().Contains(position))
		{
			return &root;
		}
		return nullptr;
	}
}
