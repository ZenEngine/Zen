#include <ZnAppCore/Windows/WindowsApplication.h>
#include <Windows.h>

namespace zen
{
    std::unique_ptr<WindowsApplication> WindowsApplication::CreateApplication()
    {
        return std::make_unique<WindowsApplication>();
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