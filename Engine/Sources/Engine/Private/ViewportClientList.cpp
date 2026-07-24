#include <ZnCore/Containers/Span.h>
#include <ZnEngine/ViewportDrawItem.h>
#include <ZnEngine/ViewportId.h>
#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnEngine/ViewportClientList.h>
#include <ZnEngine/IViewportClient.h>
#include <cstddef>

namespace zen
{
	void ViewportClientList::Add(IViewportClient* client)
	{
		if (client != nullptr)
		{
			_clients.push_back(client);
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
