#pragma once

namespace zen
{
    class NullApplication
    {
    public:
        static NullApplication* CreateApplication() { return new NullApplication(); }

        void PumpEvents();
    };

    using PlatformApplication = NullApplication;
}