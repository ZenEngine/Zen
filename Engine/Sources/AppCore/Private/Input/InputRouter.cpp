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

	void InputRouter::OnMouseMove(PlatformBaseWindow& window, float x, float y)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnMouseMove(window, x, y);
		}
	}

	void InputRouter::OnMouseButton(PlatformBaseWindow& window, MouseButton button, bool pressed)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnMouseButton(window, button, pressed);
		}
	}

	void InputRouter::OnMouseWheel(PlatformBaseWindow& window, float deltaX, float deltaY)
	{
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnMouseWheel(window, deltaX, deltaY);
		}
	}

	void InputRouter::OnKey(PlatformBaseWindow& window, Key key, bool pressed)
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
				return;
			}
		}

		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnKey(window, key, pressed);
		}
	}

	void InputRouter::OnChar(PlatformBaseWindow& window, uint32_t codepoint)
	{
		if (_swallowNextChar)
		{
			// 直前にショートカットでキーを消費したので、その文字は下流へ流さない。
			_swallowNextChar = false;
			return;
		}
		for (IWindowEventListener* listener : _listeners)
		{
			listener->OnChar(window, codepoint);
		}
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
}
