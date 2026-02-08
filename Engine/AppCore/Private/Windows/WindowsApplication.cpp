#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/Window.h>
#include <Windows.h>
#include <algorithm>

namespace zen
{
    WindowsApplication::WindowsApplication() = default;

    WindowsApplication::~WindowsApplication()
    {
        // Clean up all windows
        std::lock_guard<std::mutex> lock(_windowMutex);
        _windows.clear();
        _windowRegistry.clear();
    }

    WindowsApplication* WindowsApplication::CreateApplication()
    {
        return new WindowsApplication();
    }

    void WindowsApplication::Exec()
    {
        // メインアプリケーションループ / Main application loop
        while (!_exitRequested && GetWindowCount() > 0)
        {
            PumpEvents();
            
            // TODO: フレームタイミングとレンダリングコールバックをここに追加
            // TODO: Add frame timing and rendering callbacks here
            // 
            // 注意: Sleep(1)は一時的な実装です。
            // 実際のアプリケーションでは、FrameLimiterやレンダリングシステムが
            // 適切なフレームタイミングを制御する必要があります。
            // 
            // Note: Sleep(1) is a temporary implementation.
            // In real applications, FrameLimiter or rendering system should
            // control proper frame timing instead of this.
            ::Sleep(1);
        }
    }

    void WindowsApplication::PumpEvents()
    {
        MSG message{};
        while (::PeekMessageW(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                _exitRequested = true;
                break;
            }

            ::TranslateMessage(&message);
            ::DispatchMessageW(&message);
        }
    }

    WindowsWindow* WindowsApplication::CreateWindow(const WindowCreateInfo& createInfo)
    {
        auto window = std::make_unique<WindowsWindow>();
        
        if (!window->InitializeWindow(createInfo))
        {
            return nullptr;
        }

        WindowsWindow* windowPtr = window.get();
        HWND hwnd = window->GetHwnd();

        {
            std::lock_guard<std::mutex> lock(_windowMutex);
            _windows.push_back(std::move(window));
            _windowRegistry[hwnd] = windowPtr;
        }

        return windowPtr;
    }

    void WindowsApplication::RegisterWindow(HWND hwnd, WindowsWindow* window)
    {
        if (!hwnd || !window)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(_windowMutex);
        _windowRegistry[hwnd] = window;
    }

    void WindowsApplication::UnregisterWindow(HWND hwnd)
    {
        if (!hwnd)
        {
            return;
        }

        std::lock_guard<std::mutex> lock(_windowMutex);
        _windowRegistry.erase(hwnd);
        
        // Remove from windows vector
        _windows.erase(
            std::remove_if(_windows.begin(), _windows.end(),
                [hwnd](const std::unique_ptr<WindowsWindow>& w) {
                    return w->GetHwnd() == hwnd || !w->IsValid();
                }),
            _windows.end()
        );
    }

    WindowsWindow* WindowsApplication::GetWindowByHwnd(HWND hwnd) const
    {
        if (!hwnd)
        {
            return nullptr;
        }

        std::lock_guard<std::mutex> lock(_windowMutex);
        auto it = _windowRegistry.find(hwnd);
        return (it != _windowRegistry.end()) ? it->second : nullptr;
    }

    std::vector<WindowsWindow*> WindowsApplication::GetAllWindows() const
    {
        std::lock_guard<std::mutex> lock(_windowMutex);
        std::vector<WindowsWindow*> result;
        result.reserve(_windows.size());
        
        for (const auto& window : _windows)
        {
            if (window && window->IsValid())
            {
                result.push_back(window.get());
            }
        }
        
        return result;
    }

    size_t WindowsApplication::GetWindowCount() const
    {
        std::lock_guard<std::mutex> lock(_windowMutex);
        return _windows.size();
    }

    void WindowsApplication::RequestExit()
    {
        _exitRequested = true;
        ::PostQuitMessage(0);
    }
}