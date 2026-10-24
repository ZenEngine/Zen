#pragma once
#include <ZnAppCore/AppCoreApi.h>

namespace zen
{
    class ZNAPPCORE_API NullApplication
    {
    public:
        static NullApplication* CreateApplication() { return new NullApplication(); }

        void PumpEvents();
    };

    using PlatformApplication = NullApplication;
}