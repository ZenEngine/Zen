#include <ZnAppCore/Windows/WindowsApplication.h>
#include <ZnAppCore/Windows/WindowsWindow.h>
#include <ZnAppCore/Window.h>
#include <Windows.h>

namespace zen
{
    std::unique_ptr<WindowsApplication> WindowsApplication::CreateApplication()
    {
        return std::make_unique<WindowsApplication>();
    }

    void WindowsApplication::PumpEvents()
    {
        MSG message{};
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                // WM_DESTROY → PostQuitMessage(0) の流れでここに到達する。
                RequestExit();
                return;
            }
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
    }

    Window* WindowsApplication::MakeWindow(const WindowCreateInfo& createInfo)
    {
        auto window{ std::make_unique<WindowsWindow>() };
        if (!window->InitializeWindow(createInfo))
        {
            return nullptr;
        }
        _windows.push_back(std::move(window));
        return _windows.back().get();
    }
}