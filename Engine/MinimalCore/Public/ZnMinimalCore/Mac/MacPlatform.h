#if ZEN_PLATFORM_MAC
#pragma once

namespace zen
{
    namespace MacPlatformEnviroment
    {
        const char8_t* GetBaseDir();
    }

    namespace PlatformEnviroment = MacPlatformEnviroment;
}
#endif