#include "ZnFileSystem/PhysicalFileProvider.h"
#include <filesystem>

namespace zen
{
    IFileHandle* PhysicalFileProvider::OpenRead([[maybe_unused]] const char8_t* path)
    {
        return nullptr;
    }

    bool PhysicalFileProvider::FileExists(const char8_t* path) const
    {
        return std::filesystem::is_regular_file(path);
    }

    bool PhysicalFileProvider::CreateDirectory(const char8_t* path)
    {
        return std::filesystem::create_directory(path);
    }

    bool PhysicalFileProvider::DirectoryExists(const char8_t* path) const
    {
        return std::filesystem::is_directory(path);
    }
}
