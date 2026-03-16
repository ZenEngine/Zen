#include <ZnAppCore/Windows/WindowsWindow.h>
#include <string>

namespace zen
{
    inline constexpr wchar_t windowClassName[]{ L"ZenEngineWindow" };

    bool WindowsWindow::InitializeWindow(const WindowCreateInfo& createInfo)
    {
        const HMODULE hInstance{ GetModuleHandleW(nullptr) };

        if (!RegisterWindowClass(hInstance,::LoadIconW(hInstance, IDI_APPLICATION)))
        {
            return false;
        }

        DWORD exStyle{};
        DWORD style{};
        int32_t windowWidth{ createInfo.width };
        int32_t windowHeight{ createInfo.height };

        if (createInfo.resizable)
        {
            style |= WS_SIZEBOX | WS_MAXIMIZEBOX;
        }

        style |= WS_CLIPSIBLINGS | WS_CLIPCHILDREN | WS_SYSMENU;
        exStyle |= WS_EX_ACCEPTFILES;

        RECT windowRect
        {
            .left = 0,
            .top = 0,
            .right = createInfo.width,
            .bottom = createInfo.height
        };

        // クライアント領域からウィンドウ領域の設定を計算する。
        ::AdjustWindowRect(&windowRect, style, false);
        windowWidth = windowRect.right - windowRect.left;
        windowHeight = windowRect.bottom - windowRect.top;

        const char* title = reinterpret_cast<const char*>(createInfo.title);
        int titleLength {::MultiByteToWideChar(CP_UTF8, 0, title, -1, nullptr, 0) };
        std::wstring titleStr(titleLength, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, title, -1, &titleStr[0], titleLength);

        // WndProc の WM_NCCREATE ハンドラで GWLP_USERDATA に this を設定するために
        // lpParam として this を渡す。
        const HWND windowHandle{ CreateWindowExW(
            exStyle,
            windowClassName,
            titleStr.c_str(),
            style,
            CW_USEDEFAULT,
            CW_USEDEFAULT,
            windowWidth,
            windowHeight,
            nullptr,
            nullptr,
            hInstance,
            this
        ) };

        if (!windowHandle)
        {
            //const auto error{ getLastErrorString() };
            return false;
        }
        _windowHandle = windowHandle;

        return true;
    }

    LRESULT WindowsWindow::WindowProcedure(const HWND hWnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        switch (message)
        {
        case WM_CLOSE:
            // ユーザーがウィンドウを閉じたときにウィンドウを破棄する。
            // WM_DESTROY が続けて送られ、PostQuitMessage が呼ばれる。
            ::DestroyWindow(hWnd);
            return 0;
        case WM_DESTROY:
            // ウィンドウが破棄されたときにアプリケーション終了を要求する。
            ::PostQuitMessage(0);
            return 0;
        case WM_SIZE:
        {
            [[maybe_unused]] const uint16_t width{ LOWORD(lParam) };
            [[maybe_unused]] const uint16_t height{ HIWORD(lParam) };

            // 前の状態との差分チェックが必要かもしれない。
            //onWindowResized.broadcast(width, height);
            break;
        }
        case WM_SYSKEYDOWN:
        {
            break;
        }
        case WM_CHAR:
        {
            //const unsigned short codeUtf16{ static_cast<unsigned short>(wParam) };
            break;
        }
        case WM_ACTIVATE:
        {
            break;
        }
        case WM_POWERBROADCAST:
        {
            switch (wParam)
            {
            case PBT_APMQUERYSUSPEND:
                if (!_inSuspend)
                {
                    //CoreDelegates::getSuspendingDelegate().broadcast();
                }
                _inSuspend = true;
                return TRUE;
            case PBT_APMSUSPEND:
                if (_inSuspend)
                {
                    //CoreDelegates::getResumingDelegate().broadcast();
                }
                _inSuspend = false;
                return TRUE;
            }
            break;
        }
        default:
            break;
        }
        return DefWindowProcW(hWnd, message, wParam, lParam);
    }

    bool WindowsWindow::RegisterWindowClass(const HINSTANCE hInstance, HICON icon)
    {
        if (!hInstance)
        {
            return false;
        }

        const WNDCLASSEXW windowClass
        {
            .cbSize = sizeof(WNDCLASSEXW),
            .style = CS_OWNDC | CS_DBLCLKS,
            .lpfnWndProc = WndProc,
            .cbClsExtra = 0,
            .cbWndExtra = 0,
            .hInstance = hInstance,
            .hIcon = icon,
            .hCursor = nullptr,
            .hbrBackground = nullptr,
            .lpszMenuName = nullptr,
            .lpszClassName = windowClassName,
            .hIconSm = nullptr
        };

        if (!::RegisterClassExW(&windowClass))
        {
            return false;
        }

        return true;
    }

    void WindowsWindow::Show()
    {
        ::ShowWindow(_windowHandle, SW_SHOW);
        ::UpdateWindow(_windowHandle);
    }

    LRESULT WindowsWindow::WndProc(const HWND hWnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        WindowsWindow* window{ nullptr };
        if (message == WM_NCCREATE)
        {
            // CreateWindowExW に渡した this (lpParam) を GWLP_USERDATA に保存する。
            window = static_cast<WindowsWindow*>(reinterpret_cast<LPCREATESTRUCT>(lParam)->lpCreateParams);
            ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
        }
        else
        {
            window = reinterpret_cast<WindowsWindow*>(::GetWindowLongPtrW(hWnd, GWLP_USERDATA));
        }

        if (window)
        {
            return window->WindowProcedure(hWnd, message, wParam, lParam);
        }

        return DefWindowProcW(hWnd, message, wParam, lParam);
    }
}