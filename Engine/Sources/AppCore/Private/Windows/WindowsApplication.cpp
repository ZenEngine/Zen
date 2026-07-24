#include <ZnAppCore/PlatformBase/InputTypes.h>
#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

#include <cstdint>
#include <memory>
#include <vector>
#include <utility>
#include <windowsx.h> // GET_X_LPARAM / GET_Y_LPARAM

namespace zen
{
    namespace
    {
        // Win32の仮想キーコードをプラットフォーム非依存のKeyへ変換する。
        // 修飾キーの左右やテンキーEnterの区別はせず、左側へ集約する(ImGuiの集約Modで足りる)。
        [[nodiscard]] Key VirtualKeyToKey(WPARAM vk)
        {
            // 英字 'A'-'Z'。
            if (vk >= 'A' && vk <= 'Z')
            {
                return static_cast<Key>(static_cast<uint16_t>(Key::A) + (vk - 'A'));
            }
            // 数字 '0'-'9'(メイン行)。
            if (vk >= '0' && vk <= '9')
            {
                return static_cast<Key>(static_cast<uint16_t>(Key::Num0) + (vk - '0'));
            }
            // ファンクション VK_F1-VK_F12。
            if (vk >= VK_F1 && vk <= VK_F12)
            {
                return static_cast<Key>(static_cast<uint16_t>(Key::F1) + (vk - VK_F1));
            }
            // テンキー VK_NUMPAD0-9。
            if (vk >= VK_NUMPAD0 && vk <= VK_NUMPAD9)
            {
                return static_cast<Key>(static_cast<uint16_t>(Key::Keypad0) + (vk - VK_NUMPAD0));
            }

            switch (vk)
            {
            case VK_TAB:        return Key::Tab;
            case VK_LEFT:       return Key::LeftArrow;
            case VK_RIGHT:      return Key::RightArrow;
            case VK_UP:         return Key::UpArrow;
            case VK_DOWN:       return Key::DownArrow;
            case VK_PRIOR:      return Key::PageUp;
            case VK_NEXT:       return Key::PageDown;
            case VK_HOME:       return Key::Home;
            case VK_END:        return Key::End;
            case VK_INSERT:     return Key::Insert;
            case VK_DELETE:     return Key::Delete;
            case VK_BACK:       return Key::Backspace;
            case VK_SPACE:      return Key::Space;
            case VK_RETURN:     return Key::Enter;
            case VK_ESCAPE:     return Key::Escape;
            case VK_CONTROL:    return Key::LeftCtrl;
            case VK_SHIFT:      return Key::LeftShift;
            case VK_MENU:       return Key::LeftAlt;
            case VK_LWIN:       return Key::LeftSuper;
            case VK_RWIN:       return Key::RightSuper;
            case VK_APPS:       return Key::Menu;
            case VK_CAPITAL:    return Key::CapsLock;
            case VK_SCROLL:     return Key::ScrollLock;
            case VK_NUMLOCK:    return Key::NumLock;
            case VK_SNAPSHOT:   return Key::PrintScreen;
            case VK_PAUSE:      return Key::Pause;
            case VK_OEM_7:      return Key::Apostrophe;
            case VK_OEM_COMMA:  return Key::Comma;
            case VK_OEM_MINUS:  return Key::Minus;
            case VK_OEM_PERIOD: return Key::Period;
            case VK_OEM_2:      return Key::Slash;
            case VK_OEM_1:      return Key::Semicolon;
            case VK_OEM_PLUS:   return Key::Equal;
            case VK_OEM_4:      return Key::LeftBracket;
            case VK_OEM_5:      return Key::Backslash;
            case VK_OEM_6:      return Key::RightBracket;
            case VK_OEM_3:      return Key::GraveAccent;
            case VK_DECIMAL:    return Key::KeypadDecimal;
            case VK_DIVIDE:     return Key::KeypadDivide;
            case VK_MULTIPLY:   return Key::KeypadMultiply;
            case VK_SUBTRACT:   return Key::KeypadSubtract;
            case VK_ADD:        return Key::KeypadAdd;
            default:            return Key::Unknown;
            }
        }
    }

    WindowsApplication* currentApplication = nullptr;

    WindowsApplication::WindowsApplication(HINSTANCE hInstance, HICON icon)
        : _instanceHandle{ hInstance }
    {
        RegisterWindowClass(hInstance, icon);
    }

    LRESULT WindowsApplication::ProcessMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        // 入力イベントはリスナーへ即時転送する(ImGui IO等は次のNewFrameで消費される)。
        // ウィンドウ・終了系のみ遅延キューに積む。
        switch (message)
        {
        case WM_CLOSE:
            EnqueueMessage(hWnd, message, wParam, lParam);
            return 0;
        case WM_SIZE:
            EnqueueMessage(hWnd, message, wParam, lParam);
            return 0;
        case WM_DESTROY:
            return 0;

        //--- マウス
        case WM_MOUSEMOVE:
            if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
            {
                window->GetEventListener()->OnMouseMove(*window,
                    static_cast<float>(GET_X_LPARAM(lParam)), static_cast<float>(GET_Y_LPARAM(lParam)));
            }
            return 0;
        case WM_LBUTTONDOWN: case WM_LBUTTONDBLCLK:
        case WM_RBUTTONDOWN: case WM_RBUTTONDBLCLK:
        case WM_MBUTTONDOWN: case WM_MBUTTONDBLCLK:
        case WM_XBUTTONDOWN: case WM_XBUTTONDBLCLK:
        {
            if (WindowsWindow* window{ FindWindow(hWnd) })
            {
                MouseButton button{ MouseButton::Left };
                if (message == WM_RBUTTONDOWN || message == WM_RBUTTONDBLCLK) { button = MouseButton::Right; }
                else if (message == WM_MBUTTONDOWN || message == WM_MBUTTONDBLCLK) { button = MouseButton::Middle; }
                else if (message == WM_XBUTTONDOWN || message == WM_XBUTTONDBLCLK)
                {
                    button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? MouseButton::Extra1 : MouseButton::Extra2;
                }
                HandleMouseButton(*window, button, true);
            }
            return 0;
        }
        case WM_LBUTTONUP: case WM_RBUTTONUP: case WM_MBUTTONUP: case WM_XBUTTONUP:
        {
            if (WindowsWindow* window{ FindWindow(hWnd) })
            {
                MouseButton button{ MouseButton::Left };
                if (message == WM_RBUTTONUP) { button = MouseButton::Right; }
                else if (message == WM_MBUTTONUP) { button = MouseButton::Middle; }
                else if (message == WM_XBUTTONUP)
                {
                    button = (GET_XBUTTON_WPARAM(wParam) == XBUTTON1) ? MouseButton::Extra1 : MouseButton::Extra2;
                }
                HandleMouseButton(*window, button, false);
            }
            return 0;
        }
        case WM_MOUSEWHEEL:
            if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
            {
                window->GetEventListener()->OnMouseWheel(*window,
                    0.0f, static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA));
            }
            return 0;
        case WM_MOUSEHWHEEL:
            if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
            {
                window->GetEventListener()->OnMouseWheel(*window,
                    static_cast<float>(GET_WHEEL_DELTA_WPARAM(wParam)) / static_cast<float>(WHEEL_DELTA), 0.0f);
            }
            return 0;

        //--- キーボード
        case WM_KEYDOWN: case WM_SYSKEYDOWN:
        case WM_KEYUP: case WM_SYSKEYUP:
        {
            const bool pressed{ message == WM_KEYDOWN || message == WM_SYSKEYDOWN };
            if (const Key key{ VirtualKeyToKey(wParam) }; key != Key::Unknown)
            {
                if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
                {
                    window->GetEventListener()->OnKey(*window, key, pressed);
                }
            }
            // Alt(VK_MENU)を既定へ流すと、エディタ埋め込みの子窓では親(エディタ)へ伝播して
            // Avalonia のメニュー/アクセスキーがフォーカスを奪い、以後 Alt が子へ届かなくなる。
            // Alt は完全に消費し(メニュー起動も抑止)、F10 等その他の system key のみ既定へ流す。
            if (message == WM_SYSKEYDOWN || message == WM_SYSKEYUP)
            {
                if (wParam == VK_MENU || wParam == VK_LMENU || wParam == VK_RMENU)
                {
                    return 0;
                }
                break;
            }
            return 0;
        }
        case WM_CHAR:
        {
            WindowsWindow* window{ FindWindow(hWnd) };
            if (!window || !window->GetEventListener())
            {
                return 0;
            }
            const wchar_t unit{ static_cast<wchar_t>(wParam) };
            if (unit >= 0xD800 && unit <= 0xDBFF)
            {
                _highSurrogate = unit; // 上位サロゲートを保持して次の下位と結合
                return 0;
            }
            uint32_t codepoint{ unit };
            if (unit >= 0xDC00 && unit <= 0xDFFF && _highSurrogate != 0)
            {
                codepoint = 0x10000 + ((static_cast<uint32_t>(_highSurrogate) - 0xD800) << 10)
                    + (static_cast<uint32_t>(unit) - 0xDC00);
            }
            _highSurrogate = 0;
            window->GetEventListener()->OnChar(*window, codepoint);
            return 0;
        }

        //--- カーソル
        case WM_SETCURSOR:
            // クライアント領域はアプリ(ImGui)が決めたカーソルを再適用する。
            // 非クライアント(ボーダー等)はDefWindowProcにリサイズカーソル等を任せる。
            if (LOWORD(lParam) == HTCLIENT)
            {
                if (WindowsWindow* window{ FindWindow(hWnd) })
                {
                    window->ApplyCurrentCursor();
                    return TRUE;
                }
            }
            break;

        //--- フォーカス / DPI
        case WM_SETFOCUS: case WM_KILLFOCUS:
            if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
            {
                window->GetEventListener()->OnFocusChanged(*window, message == WM_SETFOCUS);
            }
            return 0;
        case WM_DPICHANGED:
        {
            // 推奨ウィンドウ矩形へ追従(lParam = RECT*)。
            const RECT* suggested{ reinterpret_cast<const RECT*>(lParam) };
            ::SetWindowPos(hWnd, nullptr, suggested->left, suggested->top,
                suggested->right - suggested->left, suggested->bottom - suggested->top,
                SWP_NOZORDER | SWP_NOACTIVATE);
            if (WindowsWindow* window{ FindWindow(hWnd) }; window && window->GetEventListener())
            {
                window->GetEventListener()->OnDpiChanged(*window, static_cast<float>(HIWORD(wParam)) / 96.0f);
            }
            return 0;
        }

        default:
            break;
        }
        return ::DefWindowProcW(hWnd, message, wParam, lParam);
    }

    WindowsWindow* WindowsApplication::FindWindow(HWND hWnd) const
    {
        for (const std::shared_ptr<WindowsWindow>& window : _windows)
        {
            if (window->GetHwnd() == hWnd)
            {
                return window.get();
            }
        }
        return nullptr;
    }

    void WindowsApplication::HandleMouseButton(WindowsWindow& window, MouseButton button, bool pressed)
    {
        // どれか押下中はマウスをキャプチャし、ウィンドウ外のボタンアップも受け取る。
        if (pressed)
        {
            // クリックでキーボードフォーカスを取得する。最上位窓なら DefWindowProc が
            // 担うが、エディタへ埋め込んだ子窓(別プロセス)ではクリックしても自動では
            // フォーカスが来ない。明示 SetFocus しないと Alt 等のキー入力が届かない
            // (エディタ側が AttachThreadInput で入力キューを連結済みなのでクロススレッドでも有効)。
            ::SetFocus(window.GetHwnd());
            if (_mouseButtonsDown == 0)
            {
                ::SetCapture(window.GetHwnd());
            }
            ++_mouseButtonsDown;
        }
        else
        {
            --_mouseButtonsDown;
            if (_mouseButtonsDown <= 0)
            {
                _mouseButtonsDown = 0;
                ::ReleaseCapture();
            }
        }

        if (window.GetEventListener())
        {
            window.GetEventListener()->OnMouseButton(window, button, pressed, QueryKeyModifiers());
        }
    }

    KeyModifier WindowsApplication::QueryKeyModifiers()
    {
        // GetKeyState はメッセージ処理中、そのメッセージ時点の同期キーボード状態を返す。
        // キーイベントの自前追跡と違い、修飾キーが「他ウィンドウにフォーカスがある間」に
        // 押されていても正しく拾える(埋め込みビューポートは初クリックまでフォーカスを持たない)。
        KeyModifier modifiers{ KeyModifier::None };
        if (::GetKeyState(VK_CONTROL) < 0) { modifiers |= KeyModifier::Ctrl; }
        if (::GetKeyState(VK_SHIFT) < 0) { modifiers |= KeyModifier::Shift; }
        if (::GetKeyState(VK_MENU) < 0) { modifiers |= KeyModifier::Alt; }
        if (::GetKeyState(VK_LWIN) < 0 || ::GetKeyState(VK_RWIN) < 0) { modifiers |= KeyModifier::Super; }
        return modifiers;
    }

    void WindowsApplication::EnqueueMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
		_deferredMessages.emplace_back(hWnd, message, wParam, lParam);
    }

    std::unique_ptr<WindowsApplication> WindowsApplication::CreateApplication()
    {
        const HINSTANCE hInstance{ ::GetModuleHandleW(nullptr) };
        HICON iconHandle { reinterpret_cast<HICON>(::LoadImageW(nullptr, IDI_APPLICATION, IMAGE_ICON, 0, 0, LR_DEFAULTSIZE)) };
        WindowsApplication* app = new WindowsApplication(hInstance, iconHandle);
		currentApplication = app;
        return std::unique_ptr<WindowsApplication>(app);
    }

    std::shared_ptr<PlatformBaseWindow> WindowsApplication::MakeWindow(const WindowCreateInfo& createInfo)
    {
        std::shared_ptr<WindowsWindow> window{ WindowsWindow::Make() };
		window->InitializeWindow(createInfo, _instanceHandle);
		_windows.push_back(window);
        return window;
    }

    void WindowsApplication::PumpMessages()
    {
        MSG msg{};
        while (::PeekMessageW(&msg, nullptr, 0, 0, PM_REMOVE))
        {
            ::TranslateMessage(&msg);
            ::DispatchMessageW(&msg);
        }
        ProcessDeferredEvents();
    }

    void WindowsApplication::ProcessDeferredEvents()
    {
		std::vector<DeferredMessage> messagesToProcess{ std::move(_deferredMessages) };
		_deferredMessages.clear();
        for (const DeferredMessage& message : messagesToProcess)
        {
            ProcessDeferredMessage(message);
        }
    }

    void WindowsApplication::ProcessDeferredMessage(const DeferredMessage& message)
    {
        switch (message.message)
        {
        case WM_CLOSE:
        {
            // クローズ要求は該当ウィンドウのリスナーへ通知する。処理された(true)ならウィンドウの所有者が
            // クローズ手順(キャプチャ解除→描画停止→Hide 等)を担う。未処理は従来どおりアプリ終了要求
            // (メインウィンドウの挙動は不変)。HAL はここで勝手に Hide/破棄しない。
            WindowsWindow* window{ FindWindow(message.hWnd) };
            IWindowEventListener* listener{ window != nullptr ? window->GetEventListener() : nullptr };
            if (listener == nullptr || !listener->OnCloseRequested(*window))
            {
                _exitRequested = true;
            }
            break;
        }
        case WM_SIZE:
        {
            // 最小化(サイズ0)は通知しない。スワップチェーンは0サイズにできない。
            if (message.wParam == SIZE_MINIMIZED)
            {
                break;
            }
            const uint32_t width{ LOWORD(message.lParam) };
            const uint32_t height{ HIWORD(message.lParam) };
            if (width == 0 || height == 0)
            {
                break;
            }
            for (const std::shared_ptr<WindowsWindow>& window : _windows)
            {
                if (window->GetHwnd() == message.hWnd && window->GetEventListener())
                {
                    window->GetEventListener()->OnWindowResized(*window, width, height);
                }
            }
            break;
        }
        default:
            break;
        }
    }

    LRESULT WindowsApplication::WndProc(const HWND hWnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        return currentApplication->ProcessMessage(hWnd, message, wParam, lParam);
    }

    bool WindowsApplication::RegisterWindowClass(const HINSTANCE hInstance, HICON icon)
    {
        if (!hInstance)
        {
            return false;
        }

        const WNDCLASSEXW windowClass
        {
            .cbSize = sizeof(WNDCLASSEXW),
            .style = CS_DBLCLKS,
            .lpfnWndProc = WndProc,
            .cbClsExtra = 0,
            .cbWndExtra = 0,
            .hInstance = hInstance,
            .hIcon = icon,
            .hCursor = nullptr,
            .hbrBackground = nullptr,
            .lpszMenuName = nullptr,
            .lpszClassName = WindowsWindow::windowClassName,
            .hIconSm = nullptr
        };

        if (!::RegisterClassExW(&windowClass))
        {
            return false;
        }

        return true;
    }
}