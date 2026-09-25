#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Widgets/UiContentWidget.h>
#include <ZnUiCore/Widgets/UiLeafWidget.h>

namespace zen::ui
{
	//--- UiLeafWidget

	bool UiLeafWidget::AcceptsChildren() const noexcept
	{
		return false;
	}

	uint32_t UiLeafWidget::GetMaxDataChildren() const noexcept
	{
		return 0u;
	}

	UiChildList UiLeafWidget::GetDataChildren() const noexcept
	{
		return {};
	}

	//--- UiContentWidget

	UiContentWidget::UiContentWidget() = default;
	UiContentWidget::~UiContentWidget() = default;

	void UiContentWidget::SetContent(std::unique_ptr<UiWidget> content)
	{
		if (content == nullptr)
		{
			return;	// 未設定のまま(設定済みの中身を消す操作ではない)
		}
		// 構造変更の制約: 構築時に一度だけ。差し替え・マウント後の設定は開発時の誤用として止める。
		ZEN_ASSERT_MSG(_content == nullptr, u8"中身は構築時に一度だけ設定できる(差し替えは不可)");
		ZEN_ASSERT_MSG(!IsMounted(), u8"マウント後に中身は設定できない(動的な構造は UiShow / UiForEach の経路)");
		if (_content != nullptr || IsMounted())
		{
			return;	// リリースでは黙って無視(既存の中身とツリーを壊さない)
		}
		SetParent(*content, this);
		_content = std::move(content);
		InvalidateLayout();
	}

	bool UiContentWidget::AcceptsChildren() const noexcept
	{
		return true;
	}

	void UiContentWidget::AddChildFromData(std::unique_ptr<UiWidget> child)
	{
		// マークアップの子の数は UiLayoutSerializer が GetMaxDataChildren で先に検証済み(入力検証)。
		SetContent(std::move(child));
	}

	uint32_t UiContentWidget::GetMaxDataChildren() const noexcept
	{
		return 1u;
	}

	UiChildList UiContentWidget::GetDataChildren() const noexcept
	{
		return UiChildList::Of(_content);
	}

	UiChildList UiContentWidget::GetChildren() const noexcept
	{
		return UiChildList::Of(_content);
	}

	//--- UiAlignedContent

	namespace UiAlignedContent
	{
		Vector2f Measure(UiWidget* const content, const UiConstraints& constraints)
		{
			if (content == nullptr || content->GetVisibility() == UiVisibility::Collapsed)
			{
				return Vector2f{};
			}
			const UiMargin& margin{ content->GetLayoutParams().margin };
			// 中身には margin ぶん狭い空間を渡す(unbounded 軸はそのまま)。margin が空間より大きければ 0
			// (配置の Deflate と同じ = 負の制約を渡さない)。
			const auto shrink{ [](const float extent, const float by) { return extent > by ? extent - by : 0.0f; } };
			const Vector2f available{
				constraints.HasBoundedWidth() ? shrink(constraints.max.GetX(), margin.Horizontal()) : kUiUnbounded,
				constraints.HasBoundedHeight() ? shrink(constraints.max.GetY(), margin.Vertical()) : kUiUnbounded };
			const Vector2f size{ content->Measure(UiConstraints::Loose(available)) };
			return Vector2f{ size.GetX() + margin.Horizontal(), size.GetY() + margin.Vertical() };
		}

		void Arrange(UiWidget* const content, const UiRect& finalRect)
		{
			if (content == nullptr || content->GetVisibility() == UiVisibility::Collapsed)
			{
				return;
			}
			const UiLayoutParams& params{ content->GetLayoutParams() };
			const UiRect area{ finalRect.Deflate(params.margin) };
			const Vector2f desired{ content->Measure(UiConstraints::Loose(area.size)) };
			float position[2]{};
			float size[2]{};
			for (int32_t axis{ 0 }; axis < 2; ++axis)
			{
				const UiAlignment alignment{ axis == 0 ? params.horizontalAlignment : params.verticalAlignment };
				const float areaStart{ axis == 0 ? area.Left() : area.Top() };
				const float areaSize{ area.size[axis] };
				size[axis] = alignment == UiAlignment::Stretch ? areaSize : desired[axis];
				switch (alignment)
				{
				case UiAlignment::Center:
					position[axis] = areaStart + (areaSize - size[axis]) * 0.5f;
					break;
				case UiAlignment::End:
					position[axis] = areaStart + areaSize - size[axis];
					break;
				default:	// Start / Stretch
					position[axis] = areaStart;
					break;
				}
			}
			content->Arrange(UiRect{ position[0], position[1], size[0], size[1] });
		}
	}
}
