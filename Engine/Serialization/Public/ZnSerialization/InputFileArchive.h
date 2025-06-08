#pragma once
#include "Archive.h"
#include <ZnFileSystem/FileHandle.h>
#include <memory>

namespace zen
{
    class InputFileArchive : public Archive
    {
    public:
        InputFileArchive(IFileHandle* fileHandle, int64_t capacity)
            : _fileHandle{ fileHandle }
        {
        }

    private:
        std::unique_ptr<IFileHandle> _fileHandle;
    };
}