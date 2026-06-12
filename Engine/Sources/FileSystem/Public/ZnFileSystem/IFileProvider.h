#pragma once
#include <ZnCore/Strings/String.h>
#include <memory>

namespace zen
{
    class IFileHandle;

    class IFileProvider
    {
    public:
        virtual ~IFileProvider() = default;

        virtual std::unique_ptr<IFileHandle> OpenRead(const char8_t* path) = 0;
        /** 書き込み用に開く(既存ファイルは上書き)。 */
        virtual std::unique_ptr<IFileHandle> OpenWrite(const char8_t* path) = 0;
        virtual bool FileExists(const char8_t* path) const = 0;
        // 注意: "CreateDirectory"はWin32マクロと衝突するため、UEと同じMakeDirectoryにしている。
        virtual bool MakeDirectory(const char8_t* path) = 0;
        virtual bool DirectoryExists(const char8_t* path) const = 0;

        static IFileProvider& GetPhysicalProvider();
    };
}