#if ZEN_PLATFORM_WINDOWS
#include <ZnMinimalCore/Windows/WindowsPlatformEnviroment.h>
#include <ZnMinimalCore/String.h>
#include <ZnMinimalCore/Encoding.h>
#include <Windows.h>

namespace zen
{
    namespace WindowsPlatformEnviroment
    {
        const char8_t* GetBaseDir()
        {
            static char8_t result[MAX_PATH];
            //HMODULE hCurrentModule;
            //if (::GetModuleHandleExW(GET_MODULE_HANDLE_EX_FLAG_FROM_ADDRESS | GET_MODULE_HANDLE_EX_FLAG_UNCHANGED_REFCOUNT, (LPCWSTR)&GetBaseDir, &hCurrentModule) == 0)
            //{
            //    hCurrentModule = hInstance;
            //}
            wchar_t buffer[MAX_PATH];
            ::GetModuleFileNameW(nullptr, buffer, std::size(buffer));
            Encoding::ConvertToUtf8(result, MAX_PATH, reinterpret_cast<const char16_t*>(buffer));
            return result;
        }
    }
}
#endif