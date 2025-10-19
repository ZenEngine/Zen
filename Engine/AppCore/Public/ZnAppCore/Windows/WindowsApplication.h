#pragma once

namespace zen
{
    class WindowsApplication
    {
    public:
        static WindowsApplication* CreateApplication();

        void PumpEvents();
    };
}