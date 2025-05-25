#include "ZnFileSystem/PhysicalFileProvider.h"
#include <filesystem>



namespace zen
{
    IFileHandle* PhysicalFileProvider::OpenRead(PathView path)
    {
        return nullptr;
    }

    bool PhysicalFileProvider::FileExists(PathView path) const
    {
        return std::filesystem::is_regular_file(path);
    }

    bool PhysicalFileProvider::CreateDirectory(PathView path)
    {
        return std::filesystem::create_directory(path);
    }

    bool PhysicalFileProvider::DirectoryExists(PathView path) const
    {
        return std::filesystem::is_directory(path);
    }
}
