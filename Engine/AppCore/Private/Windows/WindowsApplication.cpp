#include <ZnAppCore/Windows/WindowsApplication.h>
#include <Windows.h>
#include <thread>

namespace zen
{
    WindowsApplication* WindowsApplication::CreateApplication()
    {
        return new WindowsApplication();
    }

    void WindowsApplication::Exec()
    {
        while (PumpEvents())
        {
            std::this_thread::yield();
        }
    }

    bool WindowsApplication::PumpEvents()
    {
        MSG message{};
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE))
        {
            if (message.message == WM_QUIT)
            {
                return false;
            }
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
        return true;
    }
}