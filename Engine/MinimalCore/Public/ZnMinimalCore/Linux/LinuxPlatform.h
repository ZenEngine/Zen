#if ZEN_PLATFORM_LINUX
#pragma once

namespace zen
{
    namespace LinuxPlatformEnviroment
    {
        const char8_t* GetBaseDir();
    }

    namespace PlatformEnviroment = LinuxPlatformEnviroment;
}
#endif