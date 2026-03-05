#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/Windows/WindowThread.h>
//#include <ZenCore/Misc/CoreDelegates.hpp>
#include <string>

namespace zen
{
    inline constexpr wchar_t windowClassName[]{ L"ZenEngineWindow" };
    
    // モーダルループ処理用のタイマーID / Timer ID for modal loop handling
    inline constexpr UINT_PTR MODAL_LOOP_TIMER_ID{ 1 };
    
    // モーダルループ中の更新間隔: 16ms = 約60 FPS
    // ウィンドウドラッグ中も滑らかな更新を維持するため、60 FPSを選択
    // Timer interval during modal loop: 16ms = ~60 FPS
    // 60 FPS chosen to maintain smooth updates during window drag operations
    inline constexpr UINT MODAL_LOOP_TIMER_INTERVAL{ 16 };

    WindowsWindow::~WindowsWindow()
    {
        if (_windowHandle)
        {
            // DTC モードの場合、専用スレッドでウィンドウを破棄
            // In DTC mode, destroy window on dedicated thread
            if (_windowThread)
            {
                _windowThread->DestroyWindowOnThread(_windowHandle);
            }
            else
            {
                ::DestroyWindow(_windowHandle);
            }
            _windowHandle = nullptr;
        }
    }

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
            this  // Pass this pointer to WM_NCCREATE handler
        ) };

        if (!windowHandle)
        {
            //const auto error{ getLastErrorString() };
            return false;
        }
        _windowHandle = windowHandle;

        return true;
    }

    bool WindowsWindow::InitializeWindowOnThread(const WindowCreateInfo& createInfo, WindowThread* windowThread)
    {
        if (!windowThread || !windowThread->IsInitialized())
        {
            return false;
        }

        // CRITICAL FIX: Don't register window class on main thread
        // In DTC mode, the window class should already be registered,
        // or it will be registered when first window is created on window thread
        // Registering on wrong thread causes issues
        
        // 専用スレッドでウィンドウを作成
        // Create window on dedicated thread
        _windowThread = windowThread;
        _windowHandle = windowThread->CreateWindowOnThread(createInfo);

        if (!_windowHandle)
        {
            _windowThread = nullptr;
            return false;
        }

        // ウィンドウインスタンスポインタを設定
        // Set window instance pointer
        // NOTE: これはメインスレッドで実行されるが、ウィンドウハンドルは専用スレッドで作成されている
        // NOTE: This runs on main thread, but window handle was created on dedicated thread
        ::SetWindowLongPtrW(_windowHandle, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(this));

        return true;
    }

    void WindowsWindow::Show()
    {
        if (_windowHandle)
        {
            ::ShowWindow(_windowHandle, SW_SHOW);
            ::UpdateWindow(_windowHandle);
        }
    }

    void WindowsWindow::Hide()
    {
        if (_windowHandle)
        {
            ::ShowWindow(_windowHandle, SW_HIDE);
        }
    }

    void WindowsWindow::Close()
    {
        if (_windowHandle)
        {
            ::SendMessage(_windowHandle, WM_CLOSE, 0, 0);
        }
    }

    LRESULT WindowsWindow::WindowProcedure(const HWND hWnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        switch (message)
        {
        case WM_CLOSE:
        {
            // Handle window close request
            // TODO: Add onWindowClose delegate callback
            ::DestroyWindow(hWnd);
            return 0;
        }
        case WM_DESTROY:
        {
            // Window is being destroyed
            _windowHandle = nullptr;
            ::PostQuitMessage(0);
            return 0;
        }
        case WM_ENTERSIZEMOVE:
        {
            // ウィンドウのドラッグやリサイズが開始された
            // モーダルループに入るため、タイマーでメッセージを送り続ける
            ::SetTimer(hWnd, MODAL_LOOP_TIMER_ID, MODAL_LOOP_TIMER_INTERVAL, nullptr);
            return 0;
        }
        case WM_EXITSIZEMOVE:
        {
            // ウィンドウのドラッグやリサイズが終了した
            ::KillTimer(hWnd, MODAL_LOOP_TIMER_ID);
            return 0;
        }
        case WM_TIMER:
        {
            if (wParam == MODAL_LOOP_TIMER_ID)
            {
                // モーダルループ中でも定期的に呼ばれる
                // ここでアプリケーションのロジック更新や描画を行う
                // TODO: Add delegate callback for modal loop updates
                return 0;
            }
            break;
        }
        case WM_SIZE:
        {
            const uint16_t width{ LOWORD(lParam) };
            const uint16_t height{ HIWORD(lParam) };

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

    LRESULT WindowsWindow::WndProc(const HWND hWnd, const UINT message, const WPARAM wParam, const LPARAM lParam)
    {
        WindowsWindow* window{ nullptr };

        if (message == WM_NCCREATE)
        {
            // Store the window instance pointer during window creation
            const LPCREATESTRUCT createStruct{ reinterpret_cast<LPCREATESTRUCT>(lParam) };
            window = static_cast<WindowsWindow*>(createStruct->lpCreateParams);
            if (window)
            {
                ::SetWindowLongPtrW(hWnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(window));
            }
        }
        else
        {
            // Retrieve the window instance pointer
            window = reinterpret_cast<WindowsWindow*>(::GetWindowLongPtrW(hWnd, GWLP_USERDATA));
        }

        // Route message to the window instance if available
        if (window)
        {
            return window->WindowProcedure(hWnd, message, wParam, lParam);
        }

        return ::DefWindowProcW(hWnd, message, wParam, lParam);
    }
}