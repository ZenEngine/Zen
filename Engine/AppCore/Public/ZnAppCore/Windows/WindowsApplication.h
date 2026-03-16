#pragma once
#include <memory>

namespace zen
{
    class WindowsApplication
    {
    public:
        static std::unique_ptr<WindowsApplication> CreateApplication();


        void Exec();

        void PumpEvents();
    };

    using PlatformApplication = WindowsApplication;
}