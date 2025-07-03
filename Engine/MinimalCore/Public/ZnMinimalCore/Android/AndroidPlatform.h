#if ZEN_PLATFORM_ANDROID
#pragma once

namespace zen
{
    namespace AndroidPlatformEnviroment
    {
        const char8_t* GetBaseDir();
    }

    namespace PlatformEnviroment = AndroidPlatformEnviroment;
}
#endif