#include "ZnFileSystem/PhysicalFileProvider.h"
#include <filesystem>



namespace zen
{
    IFileHandle* PhysicalFileProvider::OpenRead(StringView path)
    {
        return nullptr;
    }

    bool PhysicalFileProvider::FileExists(StringView path) const
    {
        return std::filesystem::is_regular_file(path);
    }

    bool PhysicalFileProvider::CreateDirectory(StringView path)
    {
        return std::filesystem::create_directory(path);
    }

    bool PhysicalFileProvider::DirectoryExists(StringView path) const
    {
        return std::filesystem::is_directory(path);
    }
}
