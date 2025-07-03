#if ZEN_PLATFORM_WINDOWS
#pragma once

namespace zen
{
    namespace WindowsPlatformEnviroment
    {
        const char8_t* GetBaseDir();
    }

    namespace PlatformEnviroment = WindowsPlatformEnviroment;
}
#endif