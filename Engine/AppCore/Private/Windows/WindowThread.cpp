#include <ZnAppCore/Windows/WindowThread.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/Window.h>
#include <string>

namespace zen
{
    // ウィンドウクラス名（サービスウィンドウ用）
    // Window class name for service window
    inline constexpr wchar_t serviceWindowClassName[]{ L"ZenWindowThreadService" };

    WindowThread::WindowThread() = default;

    WindowThread::~WindowThread()
    {
        Shutdown();
    }

    bool WindowThread::Initialize()
    {
        if (_initialized)
        {
            return true;  // Already initialized
        }

        // スレッドを開始
        // Start the thread
        _running = true;
        _threadHandle = ::CreateThread(
            nullptr,           // Default security attributes
            0,                 // Default stack size
            ThreadProc,        // Thread function
            this,              // Parameter
            0,                 // Immediately running
            &_threadID         // Thread ID
        );

        if (!_threadHandle)
        {
            _running = false;
            return false;
        }

        // スレッドが初期化されるまで待機（最大5秒）
        // Wait for thread initialization (max 5 seconds)
        constexpr int maxWaitMs = 5000;
        constexpr int checkIntervalMs = 10;
        int totalWaitMs = 0;

        while (!_initialized && totalWaitMs < maxWaitMs)
        {
            ::Sleep(checkIntervalMs);
            totalWaitMs += checkIntervalMs;
        }

        if (!_initialized)
        {
            // タイムアウト - スレッドの初期化に失敗
            // Timeout - thread initialization failed
            Shutdown();
            return false;
        }

        return true;
    }

    void WindowThread::Shutdown()
    {
        if (!_running)
        {
            return;
        }

        _running = false;

        // スレッドに終了メッセージを送信
        // Send shutdown message to thread
        // CRITICAL FIX: Use PostMessage instead of SendMessage to avoid deadlock
        // PostMessage is non-blocking and won't deadlock if thread is stuck
        if (_serviceWindow && _threadID)
        {
            ::PostThreadMessageW(_threadID, WM_SHUTDOWN_WINDOW_THREAD, 0, 0);
            // Also post to service window as backup
            ::PostMessageW(_serviceWindow, WM_SHUTDOWN_WINDOW_THREAD, 0, 0);
        }

        // スレッドの終了を待機（最大3秒）
        // Wait for thread termination (max 3 seconds)
        if (_threadHandle)
        {
            ::WaitForSingleObject(_threadHandle, 3000);
            ::CloseHandle(_threadHandle);
            _threadHandle = nullptr;
        }

        _serviceWindow = nullptr;
        _threadID = 0;
        _initialized = false;
    }

    HWND WindowThread::CreateWindowOnThread(const WindowCreateInfo& info)
    {
        if (!_initialized || !_serviceWindow)
        {
            return nullptr;
        }

        // タイトルを UTF-8 から UTF-16 に変換
        // Convert title from UTF-8 to UTF-16
        // CRITICAL FIX: Store string in struct to ensure lifetime
        const char* title = reinterpret_cast<const char*>(info.title);
        int titleLength = ::MultiByteToWideChar(CP_UTF8, 0, title, -1, nullptr, 0);
        std::wstring titleStr(titleLength, L'\0');
        ::MultiByteToWideChar(CP_UTF8, 0, title, -1, &titleStr[0], titleLength);

        // WindowCreateInfo を WindowThreadCreateParams に変換
        // Convert WindowCreateInfo to WindowThreadCreateParams
        // Store wstring BEFORE setting pointer to it
        WindowThreadCreateParams params{};
        params.dwExStyle = 0;
        params.dwStyle = WS_OVERLAPPEDWINDOW | WS_VISIBLE;
        params.X = CW_USEDEFAULT;
        params.Y = CW_USEDEFAULT;
        params.nWidth = info.width;
        params.nHeight = info.height;
        params.hWndParent = nullptr;
        params.hMenu = nullptr;
        params.hInstance = ::GetModuleHandleW(nullptr);
        params.lpParam = nullptr;
        
        // CRITICAL FIX: Copy string data, not just pointer
        // We need to pass a valid string that survives until SendMessage returns
        params.lpWindowName = titleStr.c_str();

        // リサイズ可能かどうか
        // Check if resizable
        if (info.resizable)
        {
            params.dwStyle |= WS_SIZEBOX | WS_MAXIMIZEBOX;
        }

        // ウィンドウクラス名（後で設定する必要がある）
        // Window class name (needs to be set by caller)
        // TODO: This needs to be coordinated with WindowsWindow class registration
        params.lpClassName = L"ZenEngineWindow";

        // サービスウィンドウにメッセージを送信してウィンドウを作成
        // Send message to service window to create window
        // SendMessage はブロッキングなので、結果を同期的に取得できる
        // SendMessage is blocking, so we can get result synchronously
        // The titleStr is kept alive during this call since it's on the stack
        LRESULT result = ::SendMessageW(
            _serviceWindow,
            WM_CREATE_WINDOW_ON_THREAD,
            reinterpret_cast<WPARAM>(&params),
            0
        );

        return reinterpret_cast<HWND>(result);
    }

    void WindowThread::DestroyWindowOnThread(HWND hwnd)
    {
        if (!_initialized || !_serviceWindow || !hwnd)
        {
            return;
        }

        // サービスウィンドウにメッセージを送信してウィンドウを破棄
        // Send message to service window to destroy window
        ::SendMessageW(
            _serviceWindow,
            WM_DESTROY_WINDOW_ON_THREAD,
            reinterpret_cast<WPARAM>(hwnd),
            0
        );
    }

    DWORD WINAPI WindowThread::ThreadProc(LPVOID param)
    {
        WindowThread* self = static_cast<WindowThread*>(param);
        if (!self)
        {
            return 1;
        }

        // スレッドメインを実行
        // Execute thread main
        self->ThreadMain();
        return 0;
    }

    void WindowThread::ThreadMain()
    {
        // メッセージキューを作成するため、最初にPeekMessageを呼ぶ
        // Create message queue by calling PeekMessage first
        MSG dummyMessage{};
        ::PeekMessageW(&dummyMessage, nullptr, 0, 0, PM_NOREMOVE);

        // サービスウィンドウを作成
        // Create service window
        if (!CreateServiceWindow())
        {
            return;
        }

        // 初期化完了を通知
        // Signal initialization complete
        _initialized = true;

        // メッセージループ
        // Message loop
        MSG message{};
        while (_running)
        {
            BOOL result = ::GetMessageW(&message, nullptr, 0, 0);
            
            if (result == 0 || result == -1)
            {
                // WM_QUIT or error
                break;
            }

            if (message.message == WM_SHUTDOWN_WINDOW_THREAD)
            {
                break;
            }

            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }

        // サービスウィンドウを破棄
        // Destroy service window
        if (_serviceWindow)
        {
            ::DestroyWindow(_serviceWindow);
            _serviceWindow = nullptr;
        }
    }

    bool WindowThread::CreateServiceWindow()
    {
        // ウィンドウクラスを登録
        // Register window class
        HINSTANCE hInstance = ::GetModuleHandleW(nullptr);

        WNDCLASSEXW windowClass{};
        windowClass.cbSize = sizeof(WNDCLASSEXW);
        windowClass.style = 0;
        windowClass.lpfnWndProc = ServiceWndProc;
        windowClass.cbClsExtra = 0;
        windowClass.cbWndExtra = 0;
        windowClass.hInstance = hInstance;
        windowClass.hIcon = nullptr;
        windowClass.hCursor = nullptr;
        windowClass.hbrBackground = nullptr;
        windowClass.lpszMenuName = nullptr;
        windowClass.lpszClassName = serviceWindowClassName;
        windowClass.hIconSm = nullptr;

        if (!::RegisterClassExW(&windowClass))
        {
            // クラスが既に登録されている可能性がある
            // Class might already be registered
            DWORD error = ::GetLastError();
            if (error != ERROR_CLASS_ALREADY_EXISTS)
            {
                return false;
            }
        }

        // 非表示のサービスウィンドウを作成
        // Create hidden service window
        _serviceWindow = ::CreateWindowExW(
            0,                          // dwExStyle
            serviceWindowClassName,     // lpClassName
            L"ZenWindowThreadService",  // lpWindowName
            0,                          // dwStyle (no WS_VISIBLE)
            CW_USEDEFAULT,             // X
            CW_USEDEFAULT,             // Y
            CW_USEDEFAULT,             // nWidth
            CW_USEDEFAULT,             // nHeight
            nullptr,                    // hWndParent
            nullptr,                    // hMenu
            hInstance,                  // hInstance
            this                        // lpParam (pass this pointer)
        );

        return _serviceWindow != nullptr;
    }

    LRESULT CALLBACK WindowThread::ServiceWndProc(HWND hwnd, UINT msg, WPARAM wParam, LPARAM lParam)
    {
        // WM_CREATE 時に WindowThread のポインタを保存
        // Store WindowThread pointer during WM_CREATE
        if (msg == WM_CREATE)
        {
            CREATESTRUCTW* createStruct = reinterpret_cast<CREATESTRUCTW*>(lParam);
            WindowThread* self = static_cast<WindowThread*>(createStruct->lpCreateParams);
            ::SetWindowLongPtrW(hwnd, GWLP_USERDATA, reinterpret_cast<LONG_PTR>(self));
        }

        // WindowThread のポインタを取得
        // Retrieve WindowThread pointer
        WindowThread* self = reinterpret_cast<WindowThread*>(::GetWindowLongPtrW(hwnd, GWLP_USERDATA));

        switch (msg)
        {
        case WM_CREATE_WINDOW_ON_THREAD:
        {
            // このスレッドでウィンドウを作成
            // Create window on this thread
            WindowThreadCreateParams* params = reinterpret_cast<WindowThreadCreateParams*>(wParam);
            if (params)
            {
                // CRITICAL FIX: Register window class on this thread if not already registered
                // Window classes must be registered on the thread that creates windows
                HINSTANCE hInstance = params->hInstance;
                WNDCLASSEXW checkClass{};
                checkClass.cbSize = sizeof(WNDCLASSEXW);
                
                // Check if class is already registered
                if (!::GetClassInfoExW(hInstance, params->lpClassName, &checkClass))
                {
                    // Class not registered, register it now on this thread
                    // Use WindowsWindow's static methods for consistency
                    if (!WindowsWindow::RegisterWindowClass(hInstance, ::LoadIconW(hInstance, IDI_APPLICATION)))
                    {
                        // Registration failed (and it wasn't just already registered)
                        return 0;
                    }
                }

                // クライアント領域からウィンドウサイズを計算
                // Calculate window size from client area
                RECT windowRect{
                    .left = 0,
                    .top = 0,
                    .right = params->nWidth,
                    .bottom = params->nHeight
                };
                ::AdjustWindowRect(&windowRect, params->dwStyle, FALSE);
                int windowWidth = windowRect.right - windowRect.left;
                int windowHeight = windowRect.bottom - windowRect.top;

                HWND newWindow = ::CreateWindowExW(
                    params->dwExStyle,
                    params->lpClassName,
                    params->lpWindowName,
                    params->dwStyle,
                    params->X,
                    params->Y,
                    windowWidth,
                    windowHeight,
                    params->hWndParent,
                    params->hMenu,
                    params->hInstance,
                    params->lpParam
                );

                return reinterpret_cast<LRESULT>(newWindow);
            }
            return 0;
        }

        case WM_DESTROY_WINDOW_ON_THREAD:
        {
            // このスレッドでウィンドウを破棄
            // Destroy window on this thread
            HWND windowToDestroy = reinterpret_cast<HWND>(wParam);
            if (windowToDestroy)
            {
                ::DestroyWindow(windowToDestroy);
            }
            return 0;
        }

        case WM_SHUTDOWN_WINDOW_THREAD:
        {
            // スレッドを終了
            // Shutdown thread
            ::PostQuitMessage(0);
            return 0;
        }

        default:
            break;
        }

        return ::DefWindowProcW(hwnd, msg, wParam, lParam);
    }
}
