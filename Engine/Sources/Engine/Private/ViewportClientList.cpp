#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/IViewportClient.h>
#include <ZnEngine/ViewportContext.h>

namespace zen
{
	void ViewportClientList::Add(IViewportClient* client)
	{
		if (client != nullptr)
		{
			_clients.push_back(client);
		}
	}

	void ViewportClientList::Update(float deltaSeconds)
	{
		for (IViewportClient* client : _clients)
		{
			client->Update(deltaSeconds);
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
		// registry が無ければ単一 viewport とみなし先頭を返す(全画面 fallback)。
		if (_registry == nullptr)
		{
			return _clients.empty() ? nullptr : _clients.front();
		}
		for (IViewportClient* client : _clients)
		{
			const ViewportContext* context{ _registry->get(client->Viewport()) };
			if (context != nullptr && context->GetViewport().Contains(x, y))
			{
				return client;
			}
		}
		return nullptr;
	}

	InputReply ViewportClientList::OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed)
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
			IWindowEventListener* listener{ target->InputListener() };
			return listener != nullptr ? listener->OnMouseButton(window, button, pressed) : InputReply::Unhandled();
		}

		// 解放: ドラッグ中の viewport へ配り、全ボタン解放でキャプチャ解除。
		IViewportClient* target{ !(_captured == ViewportId::invalid()) ? FindByViewport(_captured) : HitTest(_lastX, _lastY) };
		InputReply reply{ InputReply::Unhandled() };
		if (target != nullptr)
		{
			if (IWindowEventListener* listener{ target->InputListener() })
			{
				reply = listener->OnMouseButton(window, button, pressed);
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
		IWindowEventListener* listener{ target->InputListener() };
		return listener != nullptr ? listener->OnMouseMove(window, x, y) : InputReply::Unhandled();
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
