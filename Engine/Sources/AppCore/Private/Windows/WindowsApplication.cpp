#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/PlatformBase/WindowEventListener.h>

#include <imgui.h>
#include <backends/imgui_impl_win32.h>

// imgui_impl_win32の入力ハンドラ(マウス・キーボード・IME等をImGuiに転送する)。
extern IMGUI_IMPL_API LRESULT ImGui_ImplWin32_WndProcHandler(HWND hWnd, UINT msg, WPARAM wParam, LPARAM lParam);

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
        // ImGuiが入力を消費した場合はここで終わり。
        if (ImGui::GetCurrentContext() != nullptr && ImGui_ImplWin32_WndProcHandler(hWnd, message, wParam, lParam))
        {
            return 1;
        }

        // 後でまとめて処理を行うため、キューイングする。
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