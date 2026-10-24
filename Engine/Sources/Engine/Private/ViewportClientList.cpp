#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/IViewportClient.h>

namespace zen
{
	void ViewportClientList::Add(IViewportClient* client)
	{
		if (client != nullptr)
		{
			_clients.push_back(client);
		}
	}

	void ViewportClientList::Remove(IViewportClient* client)
	{
		if (client == nullptr)
		{
			return;
		}
		const ViewportId removedViewport{ client->Viewport() };
		for (std::size_t i{ 0 }; i < _clients.size(); ++i)
		{
			if (_clients[i] == client)
			{
				_clients.erase(_clients.begin() + static_cast<std::ptrdiff_t>(i));
				break;
			}
		}
		// 外した viewport がフォーカス/キャプチャ中なら先頭(メイン)へ戻す(dangling 配送防止)。
		const ViewportId fallback{ _clients.empty() ? ViewportId{} : _clients.front()->Viewport() };
		if (_focused == removedViewport)
		{
			_focused = fallback;
		}
		if (_captured == removedViewport)
		{
			_captured = ViewportId{};
		}
	}

	void ViewportClientList::Replace(IViewportClient* from, IViewportClient* to)
	{
		if (to == nullptr)
		{
			Remove(from);
			return;
		}
		std::size_t index{ _clients.size() };
		for (std::size_t i{ 0 }; i < _clients.size(); ++i)
		{
			if (_clients[i] == from)
			{
				index = i;
				break;
			}
		}
		if (index == _clients.size())
		{
			_clients.push_back(to); // from 未登録=追加
		}
		else
		{
			_clients[index] = to;
		}
		// 交代前の viewport に残ったフォーカス/キャプチャは新しい所有者へ(ドラッグ中の交代でも dangling しない)。
		const ViewportId fromViewport{ from != nullptr ? from->Viewport() : ViewportId{} };
		if (_focused == fromViewport)
		{
			_focused = to->Viewport();
		}
		if (_captured == fromViewport)
		{
			_captured = to->Viewport();
		}
	}

	void ViewportClientList::SetDrawItems(Span<const ViewportDrawItem> items)
	{
		// リスト順=合成順(先頭が下)。並べ替えはしない(hit-test 側が逆順に走査する)。
		_drawItems.assign(items.begin(), items.end());
	}

	void ViewportClientList::Update(float deltaSeconds)
	{
		for (IViewportClient* client : _clients)
		{
			client->Update(deltaSeconds);
		}
	}

	void ViewportClientList::LateUpdate(float deltaSeconds)
	{
		for (IViewportClient* client : _clients)
		{
			client->LateUpdate(deltaSeconds);
		}
	}

	IViewportClient* ViewportClientList::FindByViewport(ViewportId id) const
	{
		for (IViewportClient* client : _clients)
		{
			if (client->Viewport() == id)
			{
				return client;
			}
		}
		return nullptr;
	}

	IViewportClient* ViewportClientList::HitTest(float x, float y) const
	{
		// 矩形の真実は発行側(UI layout の paint 走査)。リスト末尾=最も手前なので逆順に判定する。
		// item 未供給(=viewport が 1 枚も無いフレーム)はどこにもヒットしない。
		for (std::size_t i{ _drawItems.size() }; i-- > 0;)
		{
			const ViewportDrawItem& item{ _drawItems[i] };
			if (item.Contains(x, y))
			{
				return FindByViewport(item.id); // client 不在の viewport(プレビュー等)は素通り=下へは通さない
			}
		}
		return nullptr;
	}

	const ViewportDrawItem* ViewportClientList::FindItem(ViewportId id) const
	{
		for (const ViewportDrawItem& item : _drawItems)
		{
			if (item.id == id)
			{
				return &item;
			}
		}
		return nullptr;
	}

	void ViewportClientList::NotifyViewportSize(IViewportClient& client) const
	{
		if (const ViewportDrawItem* item{ FindItem(client.Viewport()) })
		{
			client.SetViewportSize(item->width, item->height);
		}
	}

	InputReply ViewportClientList::OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers)
	{
		if (pressed)
		{
			// ドラッグ中(_captured 有効)は同じ viewport へ。新規押下はカーソル下を hit-test しフォーカス/キャプチャ。
			IViewportClient* target{ !(_captured == ViewportId::invalid()) ? FindByViewport(_captured) : HitTest(_lastX, _lastY) };
			if (target == nullptr)
			{
				return InputReply::Unhandled();
			}
			_captured = target->Viewport();
			_focused = target->Viewport();
			++_buttonsDown;
			NotifyViewportSize(*target);
			IWindowEventListener* listener{ target->InputListener() };
			return listener != nullptr ? listener->OnMouseButton(window, button, pressed, modifiers) : InputReply::Unhandled();
		}

		// 解放: ドラッグ中の viewport へ配り、全ボタン解放でキャプチャ解除。
		IViewportClient* target{ !(_captured == ViewportId::invalid()) ? FindByViewport(_captured) : HitTest(_lastX, _lastY) };
		InputReply reply{ InputReply::Unhandled() };
		if (target != nullptr)
		{
			if (IWindowEventListener* listener{ target->InputListener() })
			{
				reply = listener->OnMouseButton(window, button, pressed, modifiers);
			}
		}
		if (_buttonsDown > 0) { --_buttonsDown; }
		if (_buttonsDown == 0) { _captured = ViewportId{}; }
		return reply;
	}

	InputReply ViewportClientList::OnMouseMove(PlatformBaseWindow& window, float x, float y)
	{
		_lastX = x;
		_lastY = y;
		IViewportClient* target{ !(_captured == ViewportId::invalid()) ? FindByViewport(_captured) : HitTest(x, y) };
		if (target == nullptr)
		{
			return InputReply::Unhandled();
		}
		// client には viewport ローカル座標で配る(ピック/ギズモ/軸ナビは viewport px 前提。
		// 全面 1 枚(x=y=0)は従来と同値、分割ペインはここで原点が合う)。キャプチャ中の枠外は負値も通す。
		float localX{ x };
		float localY{ y };
		if (const ViewportDrawItem* item{ FindItem(target->Viewport()) })
		{
			localX -= static_cast<float>(item->x);
			localY -= static_cast<float>(item->y);
		}
		NotifyViewportSize(*target);
		IWindowEventListener* listener{ target->InputListener() };
		return listener != nullptr ? listener->OnMouseMove(window, localX, localY) : InputReply::Unhandled();
	}

	InputReply ViewportClientList::OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY)
	{
		IViewportClient* target{ !(_captured == ViewportId::invalid()) ? FindByViewport(_captured) : HitTest(_lastX, _lastY) };
		if (target == nullptr)
		{
			return InputReply::Unhandled();
		}
		IWindowEventListener* listener{ target->InputListener() };
		return listener != nullptr ? listener->OnMouseWheel(window, deltaX, deltaY) : InputReply::Unhandled();
	}

	InputReply ViewportClientList::OnKey(PlatformBaseWindow& window, Key key, bool pressed)
	{
		IViewportClient* target{ FindByViewport(_focused) };
		if (target == nullptr)
		{
			return InputReply::Unhandled();
		}
		IWindowEventListener* listener{ target->InputListener() };
		return listener != nullptr ? listener->OnKey(window, key, pressed) : InputReply::Unhandled();
	}
}
