#include <ZnAppCore/PlatformBase/InputReply.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include <ZnUi/ImGuiInputBackend.h>
#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <cstdint>
#include <imgui.h>

namespace zen
{
	namespace
	{
		// zen::Key → ImGuiKey の対応。
		[[nodiscard]] ImGuiKey ToImGuiKey(Key key)
		{
			// 連続するレンジは算術で対応付ける。
			if (key >= Key::A && key <= Key::Z)
			{
				return static_cast<ImGuiKey>(ImGuiKey_A + (static_cast<int>(key) - static_cast<int>(Key::A)));
			}
			if (key >= Key::Num0 && key <= Key::Num9)
			{
				return static_cast<ImGuiKey>(ImGuiKey_0 + (static_cast<int>(key) - static_cast<int>(Key::Num0)));
			}
			if (key >= Key::F1 && key <= Key::F12)
			{
				return static_cast<ImGuiKey>(ImGuiKey_F1 + (static_cast<int>(key) - static_cast<int>(Key::F1)));
			}
			if (key >= Key::Keypad0 && key <= Key::Keypad9)
			{
				return static_cast<ImGuiKey>(ImGuiKey_Keypad0 + (static_cast<int>(key) - static_cast<int>(Key::Keypad0)));
			}

			switch (key)
			{
			case Key::Tab:           return ImGuiKey_Tab;
			case Key::LeftArrow:     return ImGuiKey_LeftArrow;
			case Key::RightArrow:    return ImGuiKey_RightArrow;
			case Key::UpArrow:       return ImGuiKey_UpArrow;
			case Key::DownArrow:     return ImGuiKey_DownArrow;
			case Key::PageUp:        return ImGuiKey_PageUp;
			case Key::PageDown:      return ImGuiKey_PageDown;
			case Key::Home:          return ImGuiKey_Home;
			case Key::End:           return ImGuiKey_End;
			case Key::Insert:        return ImGuiKey_Insert;
			case Key::Delete:        return ImGuiKey_Delete;
			case Key::Backspace:     return ImGuiKey_Backspace;
			case Key::Space:         return ImGuiKey_Space;
			case Key::Enter:         return ImGuiKey_Enter;
			case Key::Escape:        return ImGuiKey_Escape;
			case Key::LeftCtrl:      return ImGuiKey_LeftCtrl;
			case Key::LeftShift:     return ImGuiKey_LeftShift;
			case Key::LeftAlt:       return ImGuiKey_LeftAlt;
			case Key::LeftSuper:     return ImGuiKey_LeftSuper;
			case Key::RightCtrl:     return ImGuiKey_RightCtrl;
			case Key::RightShift:    return ImGuiKey_RightShift;
			case Key::RightAlt:      return ImGuiKey_RightAlt;
			case Key::RightSuper:    return ImGuiKey_RightSuper;
			case Key::Menu:          return ImGuiKey_Menu;
			case Key::Apostrophe:    return ImGuiKey_Apostrophe;
			case Key::Comma:         return ImGuiKey_Comma;
			case Key::Minus:         return ImGuiKey_Minus;
			case Key::Period:        return ImGuiKey_Period;
			case Key::Slash:         return ImGuiKey_Slash;
			case Key::Semicolon:     return ImGuiKey_Semicolon;
			case Key::Equal:         return ImGuiKey_Equal;
			case Key::LeftBracket:   return ImGuiKey_LeftBracket;
			case Key::Backslash:     return ImGuiKey_Backslash;
			case Key::RightBracket:  return ImGuiKey_RightBracket;
			case Key::GraveAccent:   return ImGuiKey_GraveAccent;
			case Key::CapsLock:      return ImGuiKey_CapsLock;
			case Key::ScrollLock:    return ImGuiKey_ScrollLock;
			case Key::NumLock:       return ImGuiKey_NumLock;
			case Key::PrintScreen:   return ImGuiKey_PrintScreen;
			case Key::Pause:         return ImGuiKey_Pause;
			case Key::KeypadDecimal: return ImGuiKey_KeypadDecimal;
			case Key::KeypadDivide:  return ImGuiKey_KeypadDivide;
			case Key::KeypadMultiply:return ImGuiKey_KeypadMultiply;
			case Key::KeypadSubtract:return ImGuiKey_KeypadSubtract;
			case Key::KeypadAdd:     return ImGuiKey_KeypadAdd;
			case Key::KeypadEnter:   return ImGuiKey_KeypadEnter;
			default:                 return ImGuiKey_None;
			}
		}

		// 修飾キーなら対応するImGuiの集約Modを返す(なければImGuiMod_None)。
		[[nodiscard]] ImGuiKey ToImGuiMod(Key key)
		{
			switch (key)
			{
			case Key::LeftCtrl:  case Key::RightCtrl:  return ImGuiMod_Ctrl;
			case Key::LeftShift: case Key::RightShift: return ImGuiMod_Shift;
			case Key::LeftAlt:   case Key::RightAlt:   return ImGuiMod_Alt;
			case Key::LeftSuper: case Key::RightSuper: return ImGuiMod_Super;
			default:                                   return ImGuiMod_None;
			}
		}

		[[nodiscard]] int ToImGuiMouseButton(MouseButton button)
		{
			switch (button)
			{
			case MouseButton::Left:   return 0;
			case MouseButton::Right:  return 1;
			case MouseButton::Middle: return 2;
			case MouseButton::Extra1: return 3;
			case MouseButton::Extra2: return 4;
			default:                  return 0;
			}
		}
	}

	InputReply ImGuiInputBackend::OnMouseMove(PlatformBaseWindow& /*window*/, float x, float y)
	{
		if (!ImGui::GetCurrentContext())
		{
			return InputReply::Unhandled();
		}
		ImGui::GetIO().AddMousePosEvent(x, y);
		return ImGui::GetIO().WantCaptureMouse ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply ImGuiInputBackend::OnMouseButton(PlatformBaseWindow& /*window*/, MouseButton button, bool pressed,
		KeyModifier /*modifiers*/)
	{
		if (!ImGui::GetCurrentContext())
		{
			return InputReply::Unhandled();
		}
		ImGui::GetIO().AddMouseButtonEvent(ToImGuiMouseButton(button), pressed);
		return ImGui::GetIO().WantCaptureMouse ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply ImGuiInputBackend::OnMouseWheel(PlatformBaseWindow& /*window*/, float deltaX, float deltaY)
	{
		if (!ImGui::GetCurrentContext())
		{
			return InputReply::Unhandled();
		}
		ImGui::GetIO().AddMouseWheelEvent(deltaX, deltaY);
		return ImGui::GetIO().WantCaptureMouse ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply ImGuiInputBackend::OnKey(PlatformBaseWindow& /*window*/, Key key, bool pressed)
	{
		if (!ImGui::GetCurrentContext())
		{
			return InputReply::Unhandled();
		}
		ImGuiIO& io{ ImGui::GetIO() };
		if (const ImGuiKey mod{ ToImGuiMod(key) }; mod != ImGuiMod_None)
		{
			io.AddKeyEvent(mod, pressed);
		}
		if (const ImGuiKey imguiKey{ ToImGuiKey(key) }; imguiKey != ImGuiKey_None)
		{
			io.AddKeyEvent(imguiKey, pressed);
		}
		return io.WantCaptureKeyboard ? InputReply::Handled() : InputReply::Unhandled();
	}

	InputReply ImGuiInputBackend::OnChar(PlatformBaseWindow& /*window*/, uint32_t codepoint)
	{
		if (!ImGui::GetCurrentContext())
		{
			return InputReply::Unhandled();
		}
		ImGui::GetIO().AddInputCharacter(codepoint);
		return ImGui::GetIO().WantCaptureKeyboard ? InputReply::Handled() : InputReply::Unhandled();
	}

	void ImGuiInputBackend::OnFocusChanged(PlatformBaseWindow& /*window*/, bool focused)
	{
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetIO().AddFocusEvent(focused);
		}
	}

	void ImGuiInputBackend::OnDpiChanged(PlatformBaseWindow& /*window*/, float dpiScale)
	{
		// 動的フォント(1.92)はFontScaleDpiの変更で再ラスタライズされるため、モニタ間移動でも
		// 文字は鮮明なまま追従する。スタイルのサイズ系(余白等)のライブ再スケールは未対応。
		if (ImGui::GetCurrentContext())
		{
			ImGui::GetStyle().FontScaleDpi = dpiScale;
		}
	}
}
