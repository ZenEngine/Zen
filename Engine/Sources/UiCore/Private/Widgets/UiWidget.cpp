#include <ZnCore/AssertionMacros.h>
#include <ZnUiCore/Animation/UiAnimationClock.h>
#include <ZnUiCore/Input/UiGestures.h>
#include <ZnUiCore/Paint/UiPaintContext.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	namespace
	{
		/**
		* ハンドル→ウィジェットの中央レジストリ(ゲームスレッド専用)。
		* ウィジェットはヒープ安定なので値はポインタでよい。generation はスロット再利用を防ぐ。
		*/
		[[nodiscard]] dod::slot_map<UiWidget*>& WidgetRegistry()
		{
			static dod::slot_map<UiWidget*> registry{};
			return registry;
		}
	}

	UiWidget::UiWidget()
	{
		_handle = WidgetRegistry().emplace(this);
		const float unitScale[2]{ 1.0f, 1.0f };
		_renderScale.SetImmediate(Span<const float>{ unitScale, 2 });
	}

	UiWidget::~UiWidget()
	{
		WidgetRegistry().erase(_handle);
	}

	UiWidget* UiWidget::Resolve(const UiWidgetHandle handle) noexcept
	{
		UiWidget* const* const slot{ WidgetRegistry().get(handle) };
		return slot != nullptr ? *slot : nullptr;
	}

	void UiWidget::AddChildFromData(std::unique_ptr<UiWidget> /*child*/)
	{
		// 子を取れない型(リーフ)にマークアップが子を書いた=データ側の誤り。
		ZEN_ASSERT_MSG(false, u8"このウィジェットは子を受け取れない(AcceptsChildren=false)");
	}

	void UiWidget::OnPropertiesChanged()
	{
		InvalidateLayout();
		InvalidatePaint();
	}

	void UiWidget::SetEnabled(const bool enabled)
	{
		if (_enabled == enabled)
		{
			return;
		}
		_enabled = enabled;
		InvalidatePaint();	// 見た目(グレーアウト等)のみ。ヒット/フォーカスは参照側が実効状態を見る
	}

	bool UiWidget::IsEnabledInHierarchy() const noexcept
	{
		for (const UiWidget* widget{ this }; widget != nullptr; widget = widget->_parent)
		{
			if (!widget->_enabled)
			{
				return false;
			}
		}
		return true;
	}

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

	void UiWidget::SetHorizontalAlignment(const UiAlignment alignment)
	{
		if (_layoutParams.horizontalAlignment == alignment)
		{
			return;
		}
		_layoutParams.horizontalAlignment = alignment;
		InvalidateLayout();
	}

	void UiWidget::SetVerticalAlignment(const UiAlignment alignment)
	{
		if (_layoutParams.verticalAlignment == alignment)
		{
			return;
		}
		_layoutParams.verticalAlignment = alignment;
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

	void UiWidget::SetGridCell(const uint16_t row, const uint16_t column, const uint16_t rowSpan, const uint16_t columnSpan)
	{
		UiLayoutParams& params{ _layoutParams };
		if (params.gridRow == row && params.gridColumn == column && params.gridRowSpan == rowSpan && params.gridColumnSpan == columnSpan)
		{
			return;
		}
		params.gridRow = row;
		params.gridColumn = column;
		params.gridRowSpan = rowSpan > 0 ? rowSpan : 1;
		params.gridColumnSpan = columnSpan > 0 ? columnSpan : 1;
		InvalidateLayout();
	}

	void UiWidget::SetDock(const UiDock dock)
	{
		if (_layoutParams.dock == dock)
		{
			return;
		}
		_layoutParams.dock = dock;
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

	void UiWidget::SetVisibility(const UiVisibility visibility)
	{
		if (_visibility == visibility)
		{
			return;
		}
		// Collapsed との行き来だけレイアウトが変わる(他は描画/ヒットのみ)。
		const bool layoutChanged{ _visibility == UiVisibility::Collapsed || visibility == UiVisibility::Collapsed };
		_visibility = visibility;
		if (layoutChanged)
		{
			InvalidateLayout();
		}
		else
		{
			InvalidatePaint();
		}
	}

	Vector2f UiWidget::Measure(const UiConstraints& constraints)
	{
		if (_visibility == UiVisibility::Collapsed)
		{
			// Collapsed = レイアウト非占有。パネル側もスキップするが、単一子コンテナ経由の安全網。
			_desiredSize = Vector2f{};
			return _desiredSize;
		}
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
		InvalidatePaint();	// 配置が動いた=自分を含む境界の記録は古い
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
		if (!IsPaintVisible())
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
		// レンダートランスフォーム(見た目だけ。レイアウト・ヒットテストには効かない)。
		const bool pushTransform{ HasRenderTransform() };
		if (pushTransform)
		{
			context.DrawList().PushTransform(GetRenderTransform());
		}
		PaintBody(context);
		if (pushTransform)
		{
			context.DrawList().PopTransform();
		}
		if (pushOpacity)
		{
			context.PopOpacity(opacity);
		}
	}

	void UiWidget::PaintBody(UiPaintContext& context)
	{
		PaintContent(context);
		const bool clip{ ClipsChildren() };
		if (clip)
		{
			context.DrawList().PushClipRect(GetArrangedRect());
		}
		for (UiWidget* const child : GetChildren())
		{
			child->Paint(context);
		}
		if (clip)
		{
			context.DrawList().PopClipRect();
		}
		PaintPostChildren(context);
	}

	void UiWidget::PaintContent(UiPaintContext& /*context*/)
	{
	}

	void UiWidget::InvalidateLayout() noexcept
	{
		// 「自分が既に dirty なら伝播不要」とは言えない(Collapsed 中の子は arrange されず
		// dirty のまま残るため、祖先側のフラグだけ先に消えていることがある)。
		// 伝播は毎回行い、祖先ループの既立打ち切りだけで償却する。
		_layoutDirty = true;
		for (UiWidget* ancestor{ _parent }; ancestor != nullptr && !ancestor->_childLayoutDirty; ancestor = ancestor->_parent)
		{
			ancestor->_childLayoutDirty = true;
		}
		InvalidatePaint();
	}

	void UiWidget::InvalidatePaint() noexcept
	{
		// 自分を含む祖先チェーン上の全境界を dirty にする(入れ子の外側境界は内側の再生結果を
		// 自分の記録に含むため、内側だけでは足りない)。既に dirty な境界に当たったら、その上は
		// 同じ経路で既に dirty 化済みなので打ち切る。
		for (UiWidget* widget{ this }; widget != nullptr; widget = widget->_parent)
		{
			if (widget->IsPaintCacheBoundary())
			{
				if (widget->_paintCacheDirty)
				{
					break;
				}
				widget->_paintCacheDirty = true;
			}
		}
		if (_root != nullptr)
		{
			_root->RequestRepaint();
		}
	}

	void UiWidget::Mount(UiRoot& root, UiMountScope& scope)
	{
		ZEN_ASSERT(_root == nullptr);
		_root = &root;
		_mountScope = &scope;
		OnMounted();
		for (const UiBindingDeclaration& declaration : _bindingDeclarations)
		{
			declaration.Execute(scope.Bindings(), root.GetScheduler());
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
		_mountScope = nullptr;
	}

	void UiWidget::MountChildren(UiRoot& root, UiMountScope& scope)
	{
		for (UiWidget* const child : GetChildren())
		{
			child->Mount(root, scope);
		}
	}

	void UiWidget::UnmountChildren()
	{
		for (UiWidget* const child : GetChildren())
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

	bool UiWidget::DeliverPointerEvent(const UiPointerEvent& event)
	{
		// ジェスチャは全部に配送する(短絡しない=複数ジェスチャの併用を壊さない)。
		// ハンドラが自分を破棄することがある(タブの × = RemoveTab)。その後はメンバに触れない。
		const UiWidgetHandle self{ _handle };
		bool consumed{ OnPointerEvent(event) };
		if (Resolve(self) != this)
		{
			return consumed;
		}
		for (const std::unique_ptr<UiGestureRecognizer>& gesture : _gestures)
		{
			consumed |= gesture->OnPointer(*this, event);
		}
		return consumed;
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

	void UiWidget::SetRenderScale(const Vector2f scale)
	{
		const float value[2]{ scale.GetX(), scale.GetY() };
		SetAnimatedValue(_renderScale, Span<const float>{ value, 2 }, kRenderScaleProperty, /*affectsLayout*/ false);
	}

	Vector2f UiWidget::GetRenderScale() const noexcept
	{
		const Span<const float> value{ _renderScale.Effective() };
		return Vector2f{ value[0], value[1] };
	}

	void UiWidget::SetRenderAngle(const float radians)
	{
		SetAnimatedValue(_renderAngle, Span<const float>{ &radians, 1 }, kRenderAngleProperty, /*affectsLayout*/ false);
	}

	void UiWidget::SetRenderOffset(const Vector2f offset)
	{
		const float value[2]{ offset.GetX(), offset.GetY() };
		SetAnimatedValue(_renderOffset, Span<const float>{ value, 2 }, kRenderOffsetProperty, /*affectsLayout*/ false);
	}

	Vector2f UiWidget::GetRenderOffset() const noexcept
	{
		const Span<const float> value{ _renderOffset.Effective() };
		return Vector2f{ value[0], value[1] };
	}

	bool UiWidget::HasRenderTransform() const noexcept
	{
		return GetRenderScale() != Vector2f{ 1.0f, 1.0f }
			|| _renderAngle.AsFloat() != 0.0f
			|| GetRenderOffset() != Vector2f{};
	}

	UiTransform2D UiWidget::GetRenderTransform() const noexcept
	{
		// pivot はウィジェット矩形に対する正規化位置(既定=中心)。
		const UiRect& rect{ _arrangedRect };
		const Vector2f pivot{
			rect.Left() + rect.Width() * _renderPivot.GetX(),
			rect.Top() + rect.Height() * _renderPivot.GetY() };
		return UiTransform2D::FromPivot(pivot, _renderAngle.AsFloat(), GetRenderScale(), GetRenderOffset());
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
