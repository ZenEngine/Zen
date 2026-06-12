#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>

namespace zen
{
    WindowsApplication* currentApplication = nullptr;

    WindowsApplication::WindowsApplication(HINSTANCE hInstance, HICON icon)
        : _instanceHandle{ hInstance }
    {
        RegisterWindowClass(hInstance, icon);
    }

    LRESULT WindowsApplication::ProcessMessage(HWND hWnd, UINT message, WPARAM wParam, LPARAM lParam)
    {
        // 後でまとめて処理を行うため、キューイングする。
        switch (message)
        {
        case WM_CLOSE:
            EnqueueMessage(hWnd, message, wParam, lParam);
			return 0;
        case WM_DESTROY:
            return 0;
        default:
            break;
        }
        return ::DefWindowProcW(hWnd, message, wParam, lParam);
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
            // @TODO: 複数ウィンドウ対応(最後のウィンドウが閉じたら終了)。
            _exitRequested = true;
            break;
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