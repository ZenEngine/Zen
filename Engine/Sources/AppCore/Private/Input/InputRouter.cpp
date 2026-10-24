#include <ZnAppCore/Input/InputRouter.h>
#include <ZnCore/Console/Console.h>

namespace zen
{
	void InputRouter::AddListener(IWindowEventListener* listener)
	{
		if (listener)
		{
			_listeners.push_back(listener);
		}
	}

	void InputRouter::OnWindowResized(PlatformBaseWindow& window, uint32_t newWidth, uint32_t newHeight)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnWindowResized(window, newWidth, newHeight);
		}
	}

	InputReply InputRouter::OnMouseMove(PlatformBaseWindow& window, float x, float y)
	{
		if (_mouseCapture != nullptr)
		{
			return _mouseCapture->OnMouseMove(window, x, y); // ドラッグ中は捕捉先へ独占配信
		}
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnMouseMove(window, x, y).IsHandled()) { return InputReply::Handled(); }
		}
		return InputReply::Unhandled();
	}

	InputReply InputRouter::OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed, KeyModifier modifiers)
	{
		if (pressed)
		{
			++_buttonsDown;
			if (_mouseCapture != nullptr)
			{
				return _mouseCapture->OnMouseButton(window, button, pressed, modifiers);
			}
			// 押下を最初に消費したリスナーをキャプチャ先にする(以後の解放までマウスを独占)。
			for (IWindowEventListener* listener : _listeners)
			{
				if (listener->OnMouseButton(window, button, pressed, modifiers).IsHandled())
				{
					_mouseCapture = listener;
					return InputReply::Handled();
				}
			}
			return InputReply::Unhandled();
		}

		// 解放: 捕捉先(or fan-out)へ配り、全ボタン解放でキャプチャを解除。
		bool handled{ false };
		if (_mouseCapture != nullptr)
		{
			handled = _mouseCapture->OnMouseButton(window, button, pressed, modifiers).IsHandled();
		}
		else
		{
			for (IWindowEventListener* listener : _listeners)
			{
				if (listener->OnMouseButton(window, button, pressed, modifiers).IsHandled()) { handled = true; break; }
			}
		}
		if (_buttonsDown > 0) { --_buttonsDown; }
		if (_buttonsDown == 0) { _mouseCapture = nullptr; }
		return handled ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply InputRouter::OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY)
	{
		if (_mouseCapture != nullptr)
		{
			return _mouseCapture->OnMouseWheel(window, deltaX, deltaY);
		}
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnMouseWheel(window, deltaX, deltaY).IsHandled()) { return InputReply::Handled(); }
		}
		return InputReply::Unhandled();
	}

	InputReply InputRouter::OnKeyEvent(PlatformBaseWindow& window, Key key, bool pressed, const KeyModifier modifiers)
	{
		// 修飾キーの集約状態を更新する(チョード判定用)。
		if (const KeyModifier modifier{ ToKeyModifier(key) }; modifier != KeyModifier::None)
		{
			_activeModifiers = pressed ? (_activeModifiers | modifier) : (_activeModifiers & ~modifier);
		}

		// 押下時にバインド済みチョードなら実行して消費(下流へ転送しない)。
		if (pressed)
		{
			if (const StringView commandLine{ _shortcuts.Find(InputChord{ key, _activeModifiers }) }; !commandLine.empty())
			{
				ConsoleRegistry::Get().Execute(commandLine);
				_swallowNextChar = true; // 同じ物理キーが生む文字を1つ飲み込む。
				return InputReply::Handled();
			}
		}

		// 修飾付きで転送する(既定実装が OnKey へ落とすので旧リスナーも動く)。
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnKeyEvent(window, key, pressed, modifiers).IsHandled()) { return InputReply::Handled(); }
		}
		return InputReply::Unhandled();
	}

	InputReply InputRouter::OnChar(PlatformBaseWindow& window, uint32_t codepoint)
	{
		if (_swallowNextChar)
		{
			// 直前にショートカットでキーを消費したので、その文字は下流へ流さない。
			_swallowNextChar = false;
			return InputReply::Handled();
		}
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnChar(window, codepoint).IsHandled()) { return InputReply::Handled(); }
		}
		return InputReply::Unhandled();
	}

	void InputRouter::OnFocusChanged(PlatformBaseWindow& window, bool focused)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnFocusChanged(window, focused);
		}
	}

	void InputRouter::OnDpiChanged(PlatformBaseWindow& window, float dpiScale)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnDpiChanged(window, dpiScale);
		}
	}

	bool InputRouter::OnCloseRequested(PlatformBaseWindow& window)
	{
		// 最初に引き受けたリスナー(その窓の所有者)が閉じる手順を担う。誰も引き受けなければアプリ終了要求。
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnCloseRequested(window)) { return true; }
		}
		return false;
	}

	bool InputRouter::OnFileDrag(PlatformBaseWindow& window, const FileDragEvent& event)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			if (listener->OnFileDrag(window, event)) { return true; }
		}
		return false;
	}
}
