#pragma once

namespace zen
{
    class WindowsApplication
    {
    public:
        static WindowsApplication* CreateApplication();


        void Exec();

        void PumpEvents();
    };

    using PlatformApplication = WindowsApplication;
}