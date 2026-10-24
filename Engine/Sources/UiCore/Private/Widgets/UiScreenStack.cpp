#include <ZnUiCore/Widgets/UiScreenStack.h>

#include <ZnUiCore/Input/UiFocusManager.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>

namespace zen::ui
{
	namespace
	{
		/** subtree の中の widget か。 */
		[[nodiscard]] bool IsWithin(const UiWidget* widget, const UiWidget& subtree) noexcept
		{
			for (const UiWidget* current{ widget }; current != nullptr; current = current->GetParent())
			{
				if (current == &subtree)
				{
					return true;
				}
			}
			return false;
		}

		/** semanticName が name の最初の子孫(自分を含む)。 */
		[[nodiscard]] UiWidget* FindByName(UiWidget& widget, const StringView name)
		{
			if (widget.GetSemanticName() == name)
			{
				return &widget;
			}
			for (UiWidget* const child : widget.GetChildren())
			{
				if (UiWidget* const found{ FindByName(*child, name) })
				{
					return found;
				}
			}
			return nullptr;
		}
	}

	std::unique_ptr<UiScreen> UiScreen::Wrap(std::unique_ptr<UiWidget> content)
	{
		auto screen{ std::make_unique<UiScreen>() };
		screen->SetInputMode(UiInputMode::All);
		if (content != nullptr)
		{
			content->SetAnchors(UiAnchorPreset::Fill);
			content->SetAnchorOffset(Vector2f{});
			screen->AddChild(std::move(content));
		}
		return screen;
	}

	UiScreenStack::UiScreenStack()
		: UiScreenStack{ { StringView{ kGameLayerName }, StringView{ kGameMenuLayerName }, StringView{ kMenuLayerName },
			StringView{ kModalLayerName } } }
	{
	}

	UiScreenStack::UiScreenStack(const std::initializer_list<StringView> layerNames)
	{
		for (const StringView name : layerNames)
		{
			ZEN_ASSERT(FindLayer(name) < 0);	// レイヤー名の重複
			_layers.Add(Layer{ String{ name }, {} });
			_counts.Add(0);
		}
	}

	UiScreenStack::~UiScreenStack() = default;

	int32_t UiScreenStack::FindLayer(const StringView name) const noexcept
	{
		for (std::size_t i{ 0 }; i < _layers.Num(); ++i)
		{
			if (_layers[i].name.ToView() == name)
			{
				return static_cast<int32_t>(i);
			}
		}
		return -1;
	}

	std::size_t UiScreenStack::LayerBegin(const int32_t layer) const noexcept
	{
		std::size_t begin{ 0 };
		for (int32_t i{ 0 }; i < layer; ++i)
		{
			begin += _counts[static_cast<std::size_t>(i)];
		}
		return begin;
	}

	UiScreen* UiScreenStack::Push(const StringView layer, std::unique_ptr<UiScreen> screen)
	{
		const int32_t layerIndex{ FindLayer(layer) };
		if (layerIndex < 0 || screen == nullptr)
		{
			return nullptr;
		}
		UiScreen* const pushed{ screen.get() };
		const std::size_t at{ LayerEnd(layerIndex) };
		SetParent(*pushed, this);
		_children.Insert(at, std::move(screen));
		Layer& target{ _layers[static_cast<std::size_t>(layerIndex)] };
		std::unique_ptr<UiMountScope>& scope{ target.scopes.Emplace(std::make_unique<UiMountScope>()) };
		++_counts[static_cast<std::size_t>(layerIndex)];
		if (IsMounted())
		{
			pushed->Mount(*GetRoot(), *scope);	// マウント後の構造変化 = 画面ごとの境界で mount(UiForEach と同じ作法)
		}
		UpdateActivation();
		InvalidateLayout();
		return pushed;
	}

	void UiScreenStack::RemoveAt(const int32_t layer, const std::size_t index)
	{
		const std::size_t begin{ LayerBegin(layer) };
		Layer& target{ _layers[static_cast<std::size_t>(layer)] };
		UiWidget& widget{ *_children[begin + index] };
		if (widget.IsMounted())
		{
			target.scopes[index]->Reset();	// binding を先に殺してから unmount(SetLayer と同じ順序)
			widget.Unmount();
		}
		if (_focusScreen == &widget)
		{
			_focusScreen = nullptr;
		}
		_children.RemoveAt(begin + index);
		target.scopes.RemoveAt(index);
		--_counts[static_cast<std::size_t>(layer)];
	}

	bool UiScreenStack::Remove(UiScreen& screen)
	{
		for (int32_t layer{ 0 }; layer < static_cast<int32_t>(_layers.Num()); ++layer)
		{
			const std::size_t begin{ LayerBegin(layer) };
			for (std::size_t i{ 0 }; i < _counts[static_cast<std::size_t>(layer)]; ++i)
			{
				if (_children[begin + i].get() == &screen)
				{
					RemoveAt(layer, i);
					UpdateActivation();
					InvalidateLayout();
					return true;
				}
			}
		}
		return false;
	}

	bool UiScreenStack::Pop(const StringView layer)
	{
		const int32_t layerIndex{ FindLayer(layer) };
		if (layerIndex < 0 || _counts[static_cast<std::size_t>(layerIndex)] == 0)
		{
			return false;
		}
		RemoveAt(layerIndex, _counts[static_cast<std::size_t>(layerIndex)] - 1);
		UpdateActivation();
		InvalidateLayout();
		return true;
	}

	void UiScreenStack::Clear(const StringView layer)
	{
		const int32_t layerIndex{ FindLayer(layer) };
		if (layerIndex < 0)
		{
			return;
		}
		while (_counts[static_cast<std::size_t>(layerIndex)] > 0)
		{
			RemoveAt(layerIndex, _counts[static_cast<std::size_t>(layerIndex)] - 1);
		}
		UpdateActivation();
		InvalidateLayout();
	}

	UiScreen* UiScreenStack::GetTop(const StringView layer) const noexcept
	{
		const int32_t layerIndex{ FindLayer(layer) };
		if (layerIndex < 0 || _counts[static_cast<std::size_t>(layerIndex)] == 0)
		{
			return nullptr;
		}
		return static_cast<UiScreen*>(_children[LayerEnd(layerIndex) - 1].get());
	}

	std::size_t UiScreenStack::GetCount(const StringView layer) const noexcept
	{
		const int32_t layerIndex{ FindLayer(layer) };
		return layerIndex < 0 ? 0 : _counts[static_cast<std::size_t>(layerIndex)];
	}

	UiScreen* UiScreenStack::GetFocusScreen() const noexcept
	{
		return _focusScreen;
	}

	UiInputMode UiScreenStack::GetEffectiveInputMode() const noexcept
	{
		for (int32_t layer{ static_cast<int32_t>(_layers.Num()) }; layer-- > 0;)
		{
			if (_counts[static_cast<std::size_t>(layer)] > 0)
			{
				const UiScreen& top{ static_cast<const UiScreen&>(*_children[LayerEnd(layer) - 1]) };
				if (top.IsActive())
				{
					return top.GetInputMode();
				}
			}
		}
		return UiInputMode::Game;
	}

	UiWidget* UiScreenStack::GetNavigationScope() noexcept
	{
		return _focusScreen;
	}

	void UiScreenStack::UpdateActivation()
	{
		UiFocusManager* const focus{ IsMounted() ? &GetRoot()->GetInputDispatcher().GetFocusManager() : nullptr };
		UiWidget* const focused{ focus != nullptr ? focus->GetFocused() : nullptr };
		UiScreen* const previousFocusScreen{ _focusScreen };
		UiScreen* focusScreen{ nullptr };
		bool blocked{ false };	// 手前に Menu の画面がある = これより奥は非アクティブ

		for (int32_t layer{ static_cast<int32_t>(_layers.Num()) }; layer-- > 0;)
		{
			const std::size_t begin{ LayerBegin(layer) };
			const std::size_t count{ _counts[static_cast<std::size_t>(layer)] };
			for (std::size_t i{ 0 }; i < count; ++i)
			{
				UiScreen& screen{ static_cast<UiScreen&>(*_children[begin + i]) };
				const bool top{ i + 1 == count };
				const bool active{ top && !blocked };
				// 表示は各レイヤーの一番上だけ。アクティブでない一番上は「見えるがヒットしない」。
				screen.SetVisibility(!top ? UiVisibility::Collapsed
					: (active ? UiVisibility::SelfHitTestInvisible : UiVisibility::HitTestInvisible));
				if (screen._active && !active)
				{
					// 非アクティブになる画面は、今のフォーカスを覚えておく(restoreFocus で戻す先)。
					if (focused != nullptr && IsWithin(focused, screen))
					{
						screen._lastFocus = focused->GetHandle();
					}
					screen._active = false;
					screen.OnDeactivated();
				}
				else if (!screen._active && active)
				{
					screen._active = true;
					screen._pendingActivation = true;	// 通知はフォーカスを入れた後
				}
				if (active && focusScreen == nullptr && screen.GetTakesFocus())
				{
					focusScreen = &screen;
				}
			}
			if (count > 0 && static_cast<const UiScreen&>(*_children[begin + count - 1]).GetInputMode() == UiInputMode::Menu)
			{
				blocked = true;
			}
		}

		_focusScreen = focusScreen;
		if (focus != nullptr)
		{
			if (focusScreen == nullptr)
			{
				// フォーカスを取る画面が無い: スタックの中にあるフォーカスは外す(非アクティブな画面が握り続けない)。
				if (focused != nullptr && IsWithin(focused, *this))
				{
					focus->SetFocus(nullptr);
				}
			}
			else if (focusScreen != previousFocusScreen || focused == nullptr || !IsWithin(focused, *focusScreen))
			{
				// フォーカス画面が変わった: 前回位置 → desiredFocus → 最初の focusable。
				UiWidget* target{ focusScreen->GetRestoreFocus() ? UiWidget::Resolve(focusScreen->_lastFocus) : nullptr };
				if (target != nullptr && (!IsWithin(target, *focusScreen) || !target->IsFocusable()))
				{
					target = nullptr;
				}
				if (target == nullptr && !focusScreen->GetDesiredFocus().IsEmpty())
				{
					target = FindByName(*focusScreen, focusScreen->GetDesiredFocus());
				}
				if (target != nullptr)
				{
					focus->SetFocus(target);
				}
				else
				{
					focus->FocusFirst(focusScreen);
				}
			}
		}

		// 活性化の通知はフォーカスを入れた後(OnActivated の中でフォーカスを前提にできる)。
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			UiScreen& screen{ static_cast<UiScreen&>(*child) };
			if (screen._active && screen._pendingActivation)
			{
				screen._pendingActivation = false;
				screen.OnActivated();
			}
		}
	}

	Vector2f UiScreenStack::MeasureContent(const UiConstraints& constraints)
	{
		Vector2f desired{};
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() == UiVisibility::Collapsed)
			{
				continue;
			}
			const Vector2f size{ child->Measure(constraints) };
			desired.SetX(desired.GetX() > size.GetX() ? desired.GetX() : size.GetX());
			desired.SetY(desired.GetY() > size.GetY() ? desired.GetY() : size.GetY());
		}
		return desired;
	}

	void UiScreenStack::ArrangeContent(const UiRect& finalRect)
	{
		// 画面はゲームUIレイヤーいっぱい(画面の中の配置は画面自身 = UiOverlay のアンカーが担う)。
		for (const std::unique_ptr<UiWidget>& child : _children)
		{
			if (child->GetVisibility() != UiVisibility::Collapsed)
			{
				child->Arrange(finalRect);
			}
		}
	}

	void UiScreenStack::MountChildren(UiRoot& root, UiMountScope& /*scope*/)
	{
		// 画面ごとの境界でマウントする(個別に pop できるように)。
		for (int32_t layer{ 0 }; layer < static_cast<int32_t>(_layers.Num()); ++layer)
		{
			const std::size_t begin{ LayerBegin(layer) };
			for (std::size_t i{ 0 }; i < _counts[static_cast<std::size_t>(layer)]; ++i)
			{
				_children[begin + i]->Mount(root, *_layers[static_cast<std::size_t>(layer)].scopes[i]);
			}
		}
		UpdateActivation();	// マウント前に積まれた画面のフォーカスはここで入れる
	}

	void UiScreenStack::UnmountChildren()
	{
		for (int32_t layer{ 0 }; layer < static_cast<int32_t>(_layers.Num()); ++layer)
		{
			const std::size_t begin{ LayerBegin(layer) };
			for (std::size_t i{ 0 }; i < _counts[static_cast<std::size_t>(layer)]; ++i)
			{
				_layers[static_cast<std::size_t>(layer)].scopes[i]->Reset();
				_children[begin + i]->Unmount();
			}
		}
		_focusScreen = nullptr;
	}
}
