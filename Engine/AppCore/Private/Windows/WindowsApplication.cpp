#include <ZnAppCore/Windows/WindowsApplication.h>
#include <Windows.h>

namespace zen
{
    WindowsApplication* WindowsApplication::CreateApplication()
    {
        return new WindowsApplication();
    }

    void WindowsApplication::Exec()
    {

    }

    void WindowsApplication::PumpEvents()
    {
        MSG message{};
        while (PeekMessage(&message, nullptr, 0, 0, PM_REMOVE))
        {
            TranslateMessage(&message);
            DispatchMessage(&message);
        }
    }
}