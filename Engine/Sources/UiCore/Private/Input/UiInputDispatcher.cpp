#include <ZnUiCore/Input/UiHitTest.h>
#include <ZnUiCore/Input/UiInputDispatcher.h>
#include <ZnUiCore/UiRoot.h>
#include <ZnUiCore/Widgets/UiWidget.h>

namespace zen::ui
{
	UiWidget* UiInputDispatcher::HitTestContent(const Vector2f position) const
	{
		// モーダル中はその部分木だけが当たる(外側は「塞ぐ」)。
		if (!_modals.IsEmpty())
		{
			const ModalEntry& modal{ _modals[_modals.Num() - 1] };
			for (std::size_t i{ modal.roots.Num() }; i-- > 0;)	// 手前(後に足したルート)から
			{
				if (UiWidget* const hit{ UiHitTest::Query(*modal.roots[i].widget, position) })
				{
					return hit;
				}
			}
			UiWidget* const passThrough{ UiWidget::Resolve(modal.passThrough) };
			return passThrough != nullptr && passThrough->IsMounted() ? UiHitTest::Query(*passThrough, position) : nullptr;
		}
		// 手前のレイヤーから探す(ゲームUIがシーン viewport スロットより先に当たる)。
		for (uint32_t layer{ UiRoot::kLayerCount }; layer-- > 0;)
		{
			if (UiWidget* const content{ _root->GetLayer(layer) })
			{
				if (UiWidget* const hit{ UiHitTest::Query(*content, position) })
				{
					return hit;
				}
			}
		}
		return nullptr;
	}

	bool UiInputDispatcher::QueuePointerEvent(const UiPointerEvent& event)
	{
		_queue.Add(QueuedEvent{ .kind = QueuedKind::Pointer, .pointer = event });

		// 消費判定は同期に返す必要がある(InputRouter のマウスキャプチャが押下消費者を記録するため)。
		// 直近 Arrange 済みツリーへのヒットテストのみ行い、配送は Dispatch まで遅延する。
		switch (event.type)
		{
		case UiPointerEventType::Down:
			// 無効ウィジェットのヒットも「塞ぐ」=消費する(下のカメラ等へ通さない)。
			// モーダル中は外側クリックも消費する(軽量モーダルの dismiss に使う)。
			_syncPressTracking = HitTestContent(event.position) != nullptr || GetTopModal() != nullptr;
			return _syncPressTracking;
		case UiPointerEventType::Up:
		{
			const bool consume{ _syncPressTracking };
			_syncPressTracking = false;
			return consume;
		}
		case UiPointerEventType::Move:
			return _syncPressTracking;
		case UiPointerEventType::Wheel:
			// ヒットパス上に wheel を欲しがるウィジェット(ScrollBox 等)がいるときだけ消費する。
			for (UiWidget* widget{ HitTestContent(event.position) }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->WantsWheelInput() && widget->IsEnabledInHierarchy())
				{
					return true;
				}
			}
			return false;
		}
		return false;
	}

	void UiInputDispatcher::QueueNavAction(const UiNavAction action)
	{
		_queue.Add(QueuedEvent{ .kind = QueuedKind::Nav, .nav = action });
	}

	bool UiInputDispatcher::IsNavigationKey(const Key key) noexcept
	{
		switch (key)
		{
		case Key::UpArrow: case Key::DownArrow: case Key::LeftArrow: case Key::RightArrow:
		case Key::Enter: case Key::Space: case Key::Tab: case Key::Escape:
			return true;
		default:
			return false;
		}
	}

	bool UiInputDispatcher::WantsTextInput() const noexcept
	{
		for (const UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
		{
			if (widget->WantsTextInput())
			{
				return widget->IsEnabledInHierarchy();
			}
		}
		return false;
	}

	bool UiInputDispatcher::QueueKeyEvent(const UiKeyEvent& event)
	{
		// 同期判定: テキスト入力中は全キー(ショートカットを含む)を UI が受ける。
		// それ以外はフォーカスがあるときのナビキーと、モーダル中の Escape だけ。
		// 消費しないキーは積まない(ゲーム側が受けたキーを UI が二重に処理しない)。
		bool wantsKeyboard{ false };
		for (const UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
		{
			if (widget->WantsKeyboard())
			{
				wantsKeyboard = widget->IsEnabledInHierarchy();
				break;
			}
		}
		// フォーカス文脈で実行できるコマンドに割り当てられたキーも消費する(テキスト入力中は widget が先に受ける)。
		const bool commandBound{ event.pressed && !wantsKeyboard
			&& _root->GetCommandRouter().CanDispatchChord(InputChord{ event.key, event.modifiers }) };
		const bool consume{ wantsKeyboard || commandBound
			|| (event.key == Key::Escape && GetTopModal() != nullptr)
			|| (_focus.GetFocused() != nullptr && IsNavigationKey(event.key)) };
		if (consume)
		{
			_queue.Add(QueuedEvent{ .kind = QueuedKind::Key, .key = event });
		}
		return consume;
	}

	bool UiInputDispatcher::QueueTextInput(const uint32_t codePoint)
	{
		if (!WantsTextInput())
		{
			return false;
		}
		_queue.Add(QueuedEvent{ .kind = QueuedKind::Text, .text = UiTextInputEvent{ codePoint } });
		return true;
	}

	bool UiInputDispatcher::QueueImeComposition(const StringView text, const std::size_t caret, const bool isResult)
	{
		if (!WantsTextInput())
		{
			return false;
		}
		_queue.Add(QueuedEvent{ .kind = QueuedKind::Ime, .ime = UiImeCompositionEvent{ String{ text }, caret, isResult } });
		return true;
	}

	void UiInputDispatcher::PushModal(UiWidget& widget, const bool lightDismiss, UiWidget* const passThrough)
	{
		ModalEntry& entry{ _modals.Emplace() };
		entry.lightDismiss = lightDismiss;
		if (passThrough != nullptr)
		{
			entry.passThrough = passThrough->GetHandle();
		}
		_pointerCapture = nullptr;
		UpdateHover(nullptr);
		AddModalRoot(widget);
	}

	void UiInputDispatcher::AddModalRoot(UiWidget& widget)
	{
		if (_modals.IsEmpty())
		{
			PushModal(widget, /*lightDismiss*/ true);
			return;
		}
		ModalRoot& root{ _modals[_modals.Num() - 1].roots.Emplace() };
		root.widget = &widget;
		if (UiWidget* const focused{ _focus.GetFocused() })
		{
			root.previousFocus = focused->GetHandle();
		}
		_focus.FocusFirst(&widget);
	}

	void UiInputDispatcher::PopModal(UiWidget& widget)
	{
		for (std::size_t i{ _modals.Num() }; i-- > 0;)
		{
			ModalEntry& entry{ _modals[i] };
			for (std::size_t r{ entry.roots.Num() }; r-- > 0;)
			{
				if (entry.roots[r].widget != &widget)
				{
					continue;
				}
				const UiWidgetHandle previous{ entry.roots[r].previousFocus };
				const bool wasTop{ i == _modals.Num() - 1 && r == entry.roots.Num() - 1 };
				entry.roots.RemoveAt(r);
				if (entry.roots.IsEmpty())
				{
					_modals.RemoveAt(i);
				}
				// フォーカスが閉じたルートの中に残っている(または無い)ときだけ以前のフォーカスへ戻す
				// (兄弟項目のホバーで既に外へ移っていれば、それを尊重する)。
				bool focusInside{ _focus.GetFocused() == nullptr };
				for (const UiWidget* w{ _focus.GetFocused() }; w != nullptr; w = w->GetParent())
				{
					if (w == &widget)
					{
						focusInside = true;
						break;
					}
				}
				if (wasTop && focusInside)
				{
					// 最前面のルートを閉じた: 以前のフォーカス(親メニューの項目など)へ戻す。
					UiWidget* const restored{ UiWidget::Resolve(previous) };
					_focus.SetFocus(restored != nullptr && restored->IsMounted() ? restored : nullptr);
				}
				return;
			}
		}
	}

	UiWidget* UiInputDispatcher::GetTopModal() const noexcept
	{
		if (_modals.IsEmpty())
		{
			return nullptr;
		}
		const ModalEntry& entry{ _modals[_modals.Num() - 1] };
		return entry.roots[entry.roots.Num() - 1].widget;
	}

	UiWidget* UiInputDispatcher::GetNavigationRoot() const noexcept
	{
		if (_modals.IsEmpty())
		{
			// レイヤーのルートに範囲を問う(画面スタックはアクティブなフォーカス画面だけを返す)。
			UiWidget* const layer{ _root->GetTopmostLayer() };
			return layer != nullptr ? layer->GetNavigationScope() : nullptr;
		}
		// フォーカスを含むルート(サブメニュー内なら親メニューへ抜けない)。無ければ最前面のルート。
		const ModalEntry& entry{ _modals[_modals.Num() - 1] };
		for (const UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
		{
			for (const ModalRoot& root : entry.roots)
			{
				if (root.widget == widget)
				{
					return root.widget;
				}
			}
		}
		return GetTopModal();
	}

	bool UiInputDispatcher::DispatchFileDrag(const UiFileDragEvent& event)
	{
		const auto sendLeave{ [&]
		{
			if (_fileDragTarget != nullptr)
			{
				UiFileDragEvent leave{ event };
				leave.kind = UiFileDragKind::Leave;
				(void)_fileDragTarget->OnFileDrag(leave);
				_fileDragTarget = nullptr;
			}
		} };
		if (event.kind == UiFileDragKind::Leave)
		{
			sendLeave();
			return false;
		}
		// 現在の受け入れ先がまだポインタの下にあるか(親チェーンに含まれるか)。
		UiWidget* const hit{ HitTestContent(event.position) };
		bool stillOver{ false };
		for (const UiWidget* widget{ hit }; widget != nullptr; widget = widget->GetParent())
		{
			if (widget == _fileDragTarget)
			{
				stillOver = true;
				break;
			}
		}
		if (_fileDragTarget != nullptr && !stillOver)
		{
			sendLeave();
		}
		if (_fileDragTarget != nullptr)
		{
			const bool accepted{ _fileDragTarget->OnFileDrag(event) };
			if (event.kind == UiFileDragKind::Drop)
			{
				_fileDragTarget = nullptr;
			}
			return accepted;
		}
		// 新しい受け入れ先を探す(Enter として問い合わせ、受け入れたら Over/Drop を続ける)。
		UiFileDragEvent enter{ event };
		enter.kind = UiFileDragKind::Enter;
		for (UiWidget* widget{ hit }; widget != nullptr; widget = widget->GetParent())
		{
			if (!widget->IsEnabledInHierarchy() || !widget->OnFileDrag(enter))
			{
				continue;
			}
			if (event.kind == UiFileDragKind::Drop)
			{
				return widget->OnFileDrag(event);
			}
			_fileDragTarget = widget;
			return true;
		}
		return false;
	}

	CursorShape UiInputDispatcher::QueryCursorShape(const Vector2f position) const
	{
		if (_pointerCapture != nullptr)
		{
			return _pointerCapture->GetCursorShape();
		}
		for (const UiWidget* widget{ HitTestContent(position) }; widget != nullptr; widget = widget->GetParent())
		{
			if (!widget->IsEnabledInHierarchy())
			{
				return CursorShape::Arrow;
			}
			const CursorShape shape{ widget->GetCursorShape() };
			if (shape != CursorShape::Arrow)
			{
				return shape;
			}
		}
		return CursorShape::Arrow;
	}

	void UiInputDispatcher::DispatchKey(const UiKeyEvent& event)
	{
		// フォーカス中のウィジェットから親へバブリング。
		for (UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
		{
			if (widget->IsEnabledInHierarchy() && widget->OnKeyEvent(event))
			{
				return;
			}
		}
		if (!event.pressed)
		{
			return;
		}
		// 未消費のキー: まずコマンド(KeyChord → 文脈のハンドラ)。
		if (_root->GetCommandRouter().DispatchChord(InputChord{ event.key, event.modifiers }))
		{
			return;
		}
		// それでも未消費ならナビへ変換する。
		UiWidget* const navigationRoot{ GetNavigationRoot() };
		switch (event.key)
		{
		case Key::Tab:
			_focus.Navigate(event.Shift() ? UiNavAction::Prev : UiNavAction::Next, navigationRoot);
			break;
		case Key::UpArrow: _focus.Navigate(UiNavAction::Up, navigationRoot); break;
		case Key::DownArrow: _focus.Navigate(UiNavAction::Down, navigationRoot); break;
		case Key::LeftArrow: _focus.Navigate(UiNavAction::Left, navigationRoot); break;
		case Key::RightArrow: _focus.Navigate(UiNavAction::Right, navigationRoot); break;
		case Key::Enter:
		case Key::Space:
			_focus.Navigate(UiNavAction::Accept, navigationRoot);
			break;
		case Key::Escape:
			if (!_modals.IsEmpty() && _modals[_modals.Num() - 1].lightDismiss)
			{
				GetTopModal()->OnLightDismiss(UiDismissReason::Escape);
			}
			break;
		default:
			break;
		}
	}

	void UiInputDispatcher::Dispatch(const float deltaSeconds)
	{
		for (std::size_t i{ 0 }; i < _queue.Num(); ++i)
		{
			const QueuedEvent event{ _queue[i] };	// 配送中の再入(SetContent等)に備えてコピー
			switch (event.kind)
			{
			case QueuedKind::Nav:
				// ナビは最上位モーダル/最前面レイヤー内で回す(メニュー表示中に背後のUIへ抜けない)。
				_focus.Navigate(event.nav, GetNavigationRoot());
				break;
			case QueuedKind::Pointer:
				DispatchPointer(event.pointer);
				break;
			case QueuedKind::Key:
				DispatchKey(event.key);
				break;
			case QueuedKind::Text:
				for (UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
				{
					if (widget->IsEnabledInHierarchy() && widget->OnTextInput(event.text))
					{
						break;
					}
				}
				break;
			case QueuedKind::Ime:
				for (UiWidget* widget{ _focus.GetFocused() }; widget != nullptr; widget = widget->GetParent())
				{
					if (widget->IsEnabledInHierarchy() && widget->OnImeComposition(event.ime))
					{
						break;
					}
				}
				break;
			}
		}
		_queue.Reset();

		// 時間依存ジェスチャ(長押し/リピート/連打ガード)は押下追跡中のウィジェットで前進する。
		if (_pointerCapture != nullptr)
		{
			_pointerCapture->TickGestures(deltaSeconds);
		}
		else if (_hovered != nullptr)
		{
			_hovered->TickGestures(deltaSeconds);
		}
	}

	void UiInputDispatcher::SetPointerCapture(UiWidget& widget) noexcept
	{
		_pointerCapture = &widget;
	}

	void UiInputDispatcher::ReleasePointerCapture(UiWidget& widget) noexcept
	{
		if (_pointerCapture == &widget)
		{
			_pointerCapture = nullptr;
		}
	}

	void UiInputDispatcher::DispatchPointer(const UiPointerEvent& event)
	{
		switch (event.type)
		{
		case UiPointerEventType::Move:
		{
			_lastPointerPosition = event.position;
			UiWidget* const hit{ HitTestContent(event.position) };
			// hover はキャプチャ中でも実ヒットに追従(ボタン外へドラッグで hover が外れる)。
			// 無効ウィジェットは hover 対象にしない(塞ぐだけ)。
			UpdateHover(hit != nullptr && hit->IsEnabledInHierarchy() ? hit : nullptr);
			if (_pointerCapture != nullptr)
			{
				// キャプチャ中は独占配送(バブリングしない)。
				(void)_pointerCapture->DeliverPointerEvent(event);
			}
			else if (_hovered != nullptr)
			{
				(void)_hovered->DeliverPointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Down:
		{
			_lastPointerPosition = event.position;
			++_pointerDownSerial;
			UiWidget* const hit{ HitTestContent(event.position) };
			if (hit == nullptr && !_modals.IsEmpty() && _modals[_modals.Num() - 1].lightDismiss)
			{
				GetTopModal()->OnLightDismiss(UiDismissReason::OutsideClick);	// 軽量モーダルの外側クリック
				break;
			}
			if (hit == nullptr || !hit->IsEnabledInHierarchy())
			{
				break;	// 無効はここで塞ぐ(消費判定は同期段で済み)
			}
			// バブリング: leaf→root。最初に反応したウィジェットが押下追跡(キャプチャ)対象。
			UiWidget* const focusedBefore{ _focus.GetFocused() };
			UiWidget* consumer{ nullptr };
			for (UiWidget* widget{ hit }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->DeliverPointerEvent(event))
				{
					consumer = widget;
					break;
				}
			}
			UiWidget* const target{ consumer != nullptr ? consumer : hit };
			// フォーカス: 追跡対象から上へ最初の focusable。配送中に自分でフォーカスを動かした
			// (ポップアップを開いた等)なら、それを尊重して上書きしない。
			if (_focus.GetFocused() == focusedBefore)
			{
				for (UiWidget* widget{ target }; widget != nullptr; widget = widget->GetParent())
				{
					if (widget->IsFocusable() && widget->IsEnabledInHierarchy())
					{
						_focus.SetFocus(widget);
						break;
					}
				}
			}
			_pointerCapture = target;	// Up まで独占配送
			break;
		}
		case UiPointerEventType::Up:
		{
			UiWidget* const target{ _pointerCapture != nullptr ? _pointerCapture : HitTestContent(event.position) };
			_pointerCapture = nullptr;
			if (target != nullptr)
			{
				(void)target->DeliverPointerEvent(event);
			}
			break;
		}
		case UiPointerEventType::Wheel:
		{
			// バブリング: leaf→root。消費したところで停止(ScrollBox のネストは内側優先)。
			for (UiWidget* widget{ HitTestContent(event.position) }; widget != nullptr; widget = widget->GetParent())
			{
				if (widget->IsEnabledInHierarchy() && widget->DeliverPointerEvent(event))
				{
					break;
				}
			}
			break;
		}
		}
	}

	void UiInputDispatcher::UpdateHover(UiWidget* hovered)
	{
		if (_hovered == hovered)
		{
			return;
		}
		UiWidget* const previous{ _hovered };
		_hovered = hovered;
		if (previous != nullptr)
		{
			previous->OnPointerLeave();
		}
		if (_hovered != nullptr)
		{
			_hovered->OnPointerEnter();
		}
	}

	void UiInputDispatcher::OnWidgetUnmounted(UiWidget& widget) noexcept
	{
		for (std::size_t i{ _modals.Num() }; i-- > 0;)
		{
			ModalEntry& entry{ _modals[i] };
			for (std::size_t r{ entry.roots.Num() }; r-- > 0;)
			{
				if (entry.roots[r].widget == &widget)
				{
					entry.roots.RemoveAt(r);	// unmount されたルートは黙って外す(フォーカス復元はしない)
				}
			}
			if (entry.roots.IsEmpty())
			{
				_modals.RemoveAt(i);
			}
		}
		if (_pointerCapture == &widget)
		{
			_pointerCapture = nullptr;
		}
		if (_hovered == &widget)
		{
			// Leave は呼ばない(unmount 経路。死にゆくウィジェットを触らない)。
			_hovered = nullptr;
		}
		if (_fileDragTarget == &widget)
		{
			_fileDragTarget = nullptr;
		}
		_focus.ClearIfFocused(widget);
	}
}
