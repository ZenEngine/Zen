#pragma once

namespace zen
{
    class WindowsApplication
    {
    public:
        static WindowsApplication* CreateApplication();


        void Exec();

        bool PumpEvents();
    };

    using PlatformApplication = WindowsApplication;
}