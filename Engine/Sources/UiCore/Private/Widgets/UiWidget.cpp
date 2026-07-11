#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	UiWidget::UiWidget() = default;
	UiWidget::~UiWidget() = default;

	void UiWidget::SetMargin(const UiMargin& margin)
	{
		if (_layoutParams.margin == margin)
		{
			return;
		}
		_layoutParams.margin = margin;
		InvalidateLayout();
	}

	void UiWidget::SetAnchors(const UiAnchors& anchors)
	{
		if (_layoutParams.anchors == anchors)
		{
			return;
		}
		_layoutParams.anchors = anchors;
		InvalidateLayout();
	}

	void UiWidget::SetAnchors(const UiAnchorPreset preset)
	{
		SetAnchors(UiAnchors::FromPreset(preset));
	}

	void UiWidget::SetAnchorOffset(const Vector2f offset)
	{
		if (_layoutParams.anchorOffset == offset)
		{
			return;
		}
		_layoutParams.anchorOffset = offset;
		InvalidateLayout();
	}

	void UiWidget::SetCrossAlignment(const UiAlignment alignment)
	{
		if (_layoutParams.crossAlignment == alignment)
		{
			return;
		}
		_layoutParams.crossAlignment = alignment;
		InvalidateLayout();
	}

	void UiWidget::SetFlexGrow(const float grow)
	{
		if (_layoutParams.flexGrow == grow)
		{
			return;
		}
		_layoutParams.flexGrow = grow;
		InvalidateLayout();
	}

	void UiWidget::SetPreferredSize(const Vector2f size)
	{
		if (_preferredSize == size)
		{
			return;
		}
		_preferredSize = size;
		InvalidateLayout();
	}

	void UiWidget::SetVisible(const bool visible)
	{
		if (_visible == visible)
		{
			return;
		}
		_visible = visible;
		InvalidatePaint();
	}

	Vector2f UiWidget::Measure(const UiConstraints& constraints)
	{
		if (_hasMeasured && !_layoutDirty && !_childLayoutDirty && constraints == _lastMeasureConstraints)
		{
			return _desiredSize;
		}

		Vector2f content{ MeasureContent(constraints) };
		if (_preferredSize.GetX() > 0.0f)
		{
			content.SetX(_preferredSize.GetX());
		}
		if (_preferredSize.GetY() > 0.0f)
		{
			content.SetY(_preferredSize.GetY());
		}
		_desiredSize = constraints.Clamp(content);
		_lastMeasureConstraints = constraints;
		_hasMeasured = true;
		return _desiredSize;
	}

	void UiWidget::Arrange(const UiRect& finalRect)
	{
		if (!_layoutDirty && !_childLayoutDirty && finalRect == _arrangedRect)
		{
			return;
		}
		_arrangedRect = finalRect;
		ArrangeContent(finalRect);
		_layoutDirty = false;
		_childLayoutDirty = false;
		if (_root != nullptr)
		{
			_root->RequestRepaint();
		}
	}

	Vector2f UiWidget::MeasureContent(const UiConstraints& /*constraints*/)
	{
		return Vector2f{};
	}

	void UiWidget::ArrangeContent(const UiRect& /*finalRect*/)
	{
	}

	void UiWidget::Paint(UiPaintContext& context)
	{
		if (!_visible)
		{
			return;
		}
		const float opacity{ GetPaintOpacity() };
		if (opacity <= 0.0f)
		{
			return;
		}
		const bool pushOpacity{ opacity < 1.0f };
		if (pushOpacity)
		{
			context.PushOpacity(opacity);
		}
		PaintContent(context);
		for (const std::unique_ptr<UiWidget>& child : GetChildren())
		{
			child->Paint(context);
		}
		if (pushOpacity)
		{
			context.PopOpacity(opacity);
		}
	}

	void UiWidget::PaintContent(UiPaintContext& /*context*/)
	{
	}

	void UiWidget::InvalidateLayout() noexcept
	{
		if (!_layoutDirty)
		{
			_layoutDirty = true;
			for (UiWidget* ancestor{ _parent }; ancestor != nullptr && !ancestor->_childLayoutDirty; ancestor = ancestor->_parent)
			{
				ancestor->_childLayoutDirty = true;
			}
		}
		if (_root != nullptr)
		{
			_root->RequestRepaint();
		}
	}

	void UiWidget::InvalidatePaint() noexcept
	{
		if (_root != nullptr)
		{
			_root->RequestRepaint();
		}
	}

	void UiWidget::Mount(UiRoot& root, UiBindingScope& scope)
	{
		ZEN_ASSERT(_root == nullptr);
		_root = &root;
		OnMounted();
		for (const UiBindingDeclaration& declaration : _bindingDeclarations)
		{
			declaration.Execute(scope, root.GetScheduler());
		}
		MountChildren(root, scope);
	}

	void UiWidget::Unmount()
	{
		if (_root == nullptr)
		{
			return;	// 非表示 UiShow の子など、既に外れている部分木
		}
		UnmountChildren();
		OnUnmounted();
		_root->NotifyWidgetUnmounted(*this);	// hover / capture / focus のぶら下がり参照を断つ
		_root = nullptr;
	}

	void UiWidget::MountChildren(UiRoot& root, UiBindingScope& scope)
	{
		for (const std::unique_ptr<UiWidget>& child : GetChildren())
		{
			child->Mount(root, scope);
		}
	}

	void UiWidget::UnmountChildren()
	{
		for (const std::unique_ptr<UiWidget>& child : GetChildren())
		{
			child->Unmount();
		}
	}

	void UiWidget::AddBindingDeclaration(UiBindingDeclaration&& declaration)
	{
		// マウント済みツリーへの後付け宣言は effect が生成されず沈黙バグになるため禁止。
		ZEN_ASSERT(_root == nullptr);
		_bindingDeclarations.Add(std::move(declaration));
	}

	UiGestureRecognizer& UiWidget::AddGesture(std::unique_ptr<UiGestureRecognizer> gesture)
	{
		ZEN_ASSERT(gesture != nullptr);
		return *_gestures.Emplace(std::move(gesture));
	}

	void UiWidget::RoutePointerEvent(const UiPointerEvent& event)
	{
		OnPointerEvent(event);
		for (const std::unique_ptr<UiGestureRecognizer>& gesture : _gestures)
		{
			gesture->OnPointer(*this, event);
		}
	}

	void UiWidget::TickGestures(const float deltaSeconds)
	{
		for (const std::unique_ptr<UiGestureRecognizer>& gesture : _gestures)
		{
			gesture->Tick(*this, deltaSeconds);
		}
	}

	void UiWidget::SetTransition(const UiPropertyId property, const float duration, const UiEasing easing)
	{
		for (UiTransitionSpec& transition : _transitions)
		{
			if (transition.property == property)
			{
				transition.duration = duration;
				transition.easing = easing;
				return;
			}
		}
		_transitions.Add(UiTransitionSpec{ property, duration, easing });
	}

	const UiTransitionSpec* UiWidget::FindTransition(const UiPropertyId property) const noexcept
	{
		for (const UiTransitionSpec& transition : _transitions)
		{
			if (transition.property == property)
			{
				return &transition;
			}
		}
		return nullptr;
	}

	void UiWidget::SetAnimatedValue(
		UiAnimatedValue& slot, const Span<const float> target, const UiPropertyId property, const bool affectsLayout)
	{
		// 同値判定は「目標値」と比較する(稼働中の再Setで同じ目標なら何もしない)。
		const Span<const float> current{ slot.Target() };
		bool same{ true };
		for (std::size_t i{ 0 }; i < current.size(); ++i)
		{
			same &= current[i] == target[i];
		}
		if (same)
		{
			return;
		}

		const UiTransitionSpec* const transition{ FindTransition(property) };
		if (transition != nullptr && transition->duration > 0.0f && _root != nullptr)
		{
			// 現在有効値スナップショットから target へ=中断可能遷移。時間はクロックが所有する。
			_root->GetAnimationClock().Start(slot, target, transition->duration, transition->easing, *this, affectsLayout);
		}
		else
		{
			slot.SetImmediate(target);
		}
		if (affectsLayout)
		{
			InvalidateLayout();
		}
		else
		{
			InvalidatePaint();
		}
	}
}
