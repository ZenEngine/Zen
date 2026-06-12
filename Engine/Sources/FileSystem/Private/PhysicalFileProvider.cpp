#include "ZnFileSystem/PhysicalFileProvider.h"
#include "ZnFileSystem/FileHandle.h"
#include <filesystem>

namespace zen
{
    std::unique_ptr<IFileHandle> PhysicalFileProvider::OpenRead([[maybe_unused]] const char8_t* path)
    {
		// PhysicalFileProvider[PlatformName]で実装が行われるため、ここではnullptrを返す。
        return nullptr;
    }

    std::unique_ptr<IFileHandle> PhysicalFileProvider::OpenWrite([[maybe_unused]] const char8_t* path)
    {
		// PhysicalFileProvider[PlatformName]で実装が行われるため、ここではnullptrを返す。
        return nullptr;
    }

    bool PhysicalFileProvider::FileExists(const char8_t* path) const
    {
        std::error_code ec;
        bool result{ std::filesystem::is_regular_file(path, ec) };
        return !ec && result;
    }

    bool PhysicalFileProvider::MakeDirectory(const char8_t* path)
    {
        std::error_code ec;
        bool result{ std::filesystem::create_directory(path, ec) };
        return !ec && result;
    }

    bool PhysicalFileProvider::DirectoryExists(const char8_t* path) const
    {
        std::error_code ec;
        bool result{ std::filesystem::is_directory(path, ec) };
        return !ec && result;
    }
}
