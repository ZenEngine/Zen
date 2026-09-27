#include <ZnAppCore/PlatformBase/PlatformBaseWindow.h>
#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>
#include "WindowsDropTarget.h"
#include <ole2.h>

#include <utility>
#include <windowsx.h> // GET_X_LPARAM / GET_Y_LPARAM
#include <imm.h>
#pragma comment(lib, "imm32.lib")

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
        // OLE(D&D / IFileDialog)。既に STA 初期化済みなら S_FALSE、MTA なら失敗=D&D 無効で続行。
        _oleInitialized = SUCCEEDED(::OleInitialize(nullptr));
    }

    WindowsApplication::~WindowsApplication()
    {
        for (const auto& [hWnd, target] : _dropTargets)
        {
            ::RevokeDragDrop(hWnd);
            target->Release();
        }
        _dropTargets.clear();
        if (_oleInitialized)
        {
            ::OleUninitialize();
        }
    }

    bool WindowsApplication::DispatchFileDrag(const HWND hWnd, const FileDragEvent& event)
    {
        WindowsWindow* const window{ FindWindow(hWnd) };
        IWindowEventListener* const listener{ window != nullptr ? window->GetEventListener() : nullptr };
        return listener != nullptr && listener->OnFileDrag(*window, event);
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

        //--- ペン(ペンタブレット)の筆圧: WM_POINTER* から読むだけで、既定処理へ流して従来のマウスメッセージも生成させる
        //    (EnableMouseInPointer は使わない = 入力経路は変えず、筆圧という属性だけ足す)。
#if defined(WM_POINTERUPDATE)
        case WM_POINTERDOWN: case WM_POINTERUPDATE: case WM_POINTERUP: case WM_POINTERLEAVE:
        {
            if (WindowsWindow* window{ FindWindow(hWnd) })
            {
                const UINT32 pointerId{ GET_POINTERID_WPARAM(wParam) };
                POINTER_INPUT_TYPE type{};
                POINTER_PEN_INFO pen{};
                const bool isPen{ ::GetPointerType(pointerId, &type) != FALSE && type == PT_PEN };
                if (isPen && message != WM_POINTERUP && message != WM_POINTERLEAVE && ::GetPointerPenInfo(pointerId, &pen) != FALSE)
                {
                    // pressure は 0..1024(接触していない hover は 0 → 触れていない間は全圧扱いにしない = 0)。
                    const bool inContact{ (pen.pointerInfo.pointerFlags & POINTER_FLAG_INCONTACT) != 0 };
                    window->SetPenState(true, inContact ? static_cast<float>(pen.pressure) / 1024.0f : 0.0f);
                }
                else
                {
                    window->SetPenState(false, 1.0f);
                }
            }
            break; // 既定処理へ(マウスメッセージの合成)
        }
#endif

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
                    window->GetEventListener()->OnKeyEvent(*window, key, pressed, QueryKeyModifiers());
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
        //--- IME(未確定文字列)
        case WM_IME_STARTCOMPOSITION:
        {
            WindowsWindow* window{ FindWindow(hWnd) };
            _listenerOwnsComposition = false;
            if (window && window->GetEventListener())
            {
                const ImeCompositionEvent event{ .kind = ImeCompositionKind::Start };
                _listenerOwnsComposition = window->GetEventListener()->OnImeComposition(*window, event).IsHandled();
            }
            // リスナー所有なら 0 を返して IME 既定の合成窓を出さない(未確定文字列はリスナーが描く)。
            if (_listenerOwnsComposition)
            {
                return 0;
            }
            break;
        }
        case WM_IME_COMPOSITION:
        {
            WindowsWindow* window{ FindWindow(hWnd) };
            if (!_listenerOwnsComposition || !window || !window->GetEventListener())
            {
                break;	// 既定(WM_IME_CHAR → WM_CHAR で確定文字が届く)
            }
            if (const HIMC context{ ::ImmGetContext(hWnd) })
            {
                if (lParam & GCS_RESULTSTR)
                {
                    (void)DispatchImeString(*window, context, GCS_RESULTSTR, ImeCompositionKind::Result);
                }
                if (lParam & GCS_COMPSTR)
                {
                    (void)DispatchImeString(*window, context, GCS_COMPSTR, ImeCompositionKind::Update);
                }
                ::ImmReleaseContext(hWnd, context);
            }
            return 0;	// DefWindowProc を呼ばない=WM_IME_CHAR を生成させない(二重入力防止)
        }
        case WM_IME_ENDCOMPOSITION:
        {
            WindowsWindow* window{ FindWindow(hWnd) };
            if (_listenerOwnsComposition && window && window->GetEventListener())
            {
                const ImeCompositionEvent event{ .kind = ImeCompositionKind::End };
                window->GetEventListener()->OnImeComposition(*window, event);
                _listenerOwnsComposition = false;
                return 0;
            }
            break;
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

    bool WindowsApplication::DispatchImeString(WindowsWindow& window, const HIMC context, const DWORD what, const ImeCompositionKind kind)
    {
        const LONG bytes{ ::ImmGetCompositionStringW(context, what, nullptr, 0) };
        std::wstring wide{};
        if (bytes > 0)
        {
            wide.resize(static_cast<std::size_t>(bytes) / sizeof(wchar_t));
            ::ImmGetCompositionStringW(context, what, wide.data(), static_cast<DWORD>(bytes));
        }
        // キャレット(未確定文字列内・UTF-16 単位)→ UTF-8 バイト位置へ。
        std::size_t caretUnits{ 0 };
        if (kind == ImeCompositionKind::Update)
        {
            const LONG cursor{ ::ImmGetCompositionStringW(context, GCS_CURSORPOS, nullptr, 0) };
            caretUnits = cursor > 0 ? static_cast<std::size_t>(cursor) : 0;
            if (caretUnits > wide.size())
            {
                caretUnits = wide.size();
            }
        }
        _imeUtf8.clear();
        std::size_t caretBytes{ 0 };
        const auto appendUtf8{ [this](const uint32_t codePoint)
        {
            if (codePoint < 0x80u) { _imeUtf8.push_back(static_cast<char8_t>(codePoint)); }
            else if (codePoint < 0x800u)
            {
                _imeUtf8.push_back(static_cast<char8_t>(0xC0u | (codePoint >> 6)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | (codePoint & 0x3Fu)));
            }
            else if (codePoint < 0x10000u)
            {
                _imeUtf8.push_back(static_cast<char8_t>(0xE0u | (codePoint >> 12)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | ((codePoint >> 6) & 0x3Fu)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | (codePoint & 0x3Fu)));
            }
            else
            {
                _imeUtf8.push_back(static_cast<char8_t>(0xF0u | (codePoint >> 18)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | ((codePoint >> 12) & 0x3Fu)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | ((codePoint >> 6) & 0x3Fu)));
                _imeUtf8.push_back(static_cast<char8_t>(0x80u | (codePoint & 0x3Fu)));
            }
        } };
        for (std::size_t i{ 0 }; i < wide.size(); ++i)
        {
            if (i == caretUnits)
            {
                caretBytes = _imeUtf8.size();
            }
            uint32_t codePoint{ wide[i] };
            if (codePoint >= 0xD800u && codePoint <= 0xDBFFu && i + 1 < wide.size())
            {
                const uint32_t low{ wide[i + 1] };
                if (low >= 0xDC00u && low <= 0xDFFFu)
                {
                    codePoint = 0x10000u + ((codePoint - 0xD800u) << 10) + (low - 0xDC00u);
                    ++i;
                }
            }
            appendUtf8(codePoint);
        }
        if (caretUnits >= wide.size())
        {
            caretBytes = _imeUtf8.size();
        }
        const ImeCompositionEvent event{ .kind = kind, .text = _imeUtf8.data(), .length = _imeUtf8.size(), .caret = caretBytes };
        return window.GetEventListener()->OnImeComposition(window, event).IsHandled();
    }

    bool WindowsApplication::GetClipboardText(String& out)
    {
        if (!::IsClipboardFormatAvailable(CF_UNICODETEXT) || !::OpenClipboard(nullptr))
        {
            return false;
        }
        bool result{ false };
        if (const HANDLE handle{ ::GetClipboardData(CF_UNICODETEXT) })
        {
            if (const wchar_t* wide{ static_cast<const wchar_t*>(::GlobalLock(handle)) })
            {
                const int needed{ ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, nullptr, 0, nullptr, nullptr) };
                if (needed > 1)
                {
                    std::string utf8(static_cast<std::size_t>(needed), '\0');
                    ::WideCharToMultiByte(CP_UTF8, 0, wide, -1, utf8.data(), needed, nullptr, nullptr);
                    out = String{ StringView{ reinterpret_cast<const char8_t*>(utf8.data()), static_cast<std::size_t>(needed - 1) } };
                    result = true;
                }
                else
                {
                    out = String{};
                    result = true;
                }
                ::GlobalUnlock(handle);
            }
        }
        ::CloseClipboard();
        return result;
    }

    bool WindowsApplication::SetClipboardText(const StringView text)
    {
        const int needed{ ::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text.GetData()),
            static_cast<int>(text.Len()), nullptr, 0) };
        const HGLOBAL memory{ ::GlobalAlloc(GMEM_MOVEABLE, static_cast<SIZE_T>(needed + 1) * sizeof(wchar_t)) };
        if (memory == nullptr)
        {
            return false;
        }
        if (wchar_t* wide{ static_cast<wchar_t*>(::GlobalLock(memory)) })
        {
            if (needed > 0)
            {
                ::MultiByteToWideChar(CP_UTF8, 0, reinterpret_cast<const char*>(text.GetData()),
                    static_cast<int>(text.Len()), wide, needed);
            }
            wide[needed] = L'\0';
            ::GlobalUnlock(memory);
        }
        if (!::OpenClipboard(nullptr))
        {
            ::GlobalFree(memory);
            return false;
        }
        ::EmptyClipboard();
        const bool ok{ ::SetClipboardData(CF_UNICODETEXT, memory) != nullptr };
        ::CloseClipboard();
        if (!ok)
        {
            ::GlobalFree(memory);
        }
        return ok;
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
        if (_oleInitialized)
        {
            // ファイル D&D の受け口(CF_HDROP)。窓ごとに 1 つ。
            WindowsDropTarget* const target{ new WindowsDropTarget(*this, window->GetHwnd()) };
            if (SUCCEEDED(::RegisterDragDrop(window->GetHwnd(), target)))
            {
                _dropTargets.emplace_back(window->GetHwnd(), target);
            }
            else
            {
                target->Release();
            }
        }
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