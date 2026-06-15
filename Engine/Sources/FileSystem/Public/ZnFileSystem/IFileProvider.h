#pragma once
#include <ZnFileSystem/FileSystemApi.h>
#include <ZnCore/Misc/Path.h>
#include <memory>

namespace zen
{
    class IFileHandle;

    class ZNFILESYSTEM_API IFileProvider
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

        std::unique_ptr<IFileHandle> OpenRead(PathView path);
        std::unique_ptr<IFileHandle> OpenWrite(PathView path);
        bool FileExists(PathView path) const;
        bool MakeDirectory(PathView path);
        bool MakeDirectoryTree(PathView path);
        bool DirectoryExists(PathView path) const;

        static IFileProvider& GetPhysicalProvider();
    };
}
