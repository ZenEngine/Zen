#include <ZnCore/Io/FileHelper.h>
#include <ZnCore/Io/FileProviderManager.h>
#include <ZnFileSystem/IFileProvider.h>
//#include <ZnSerialization/InputFileArchive.h>
#include <memory>

namespace zen
{
    namespace FileHelper
    {
        void ReadFileAsBytes(const char8_t* filename, std::vector<std::byte>& outResult)
        {
            //IFileHandle* fileHandle{ FileProviderManager().GetInstance().GetPhysicalFileProvider().OpenRead(filename) };
            //InputFileArchive ar{ fileHandle, fileHandle->Size() };
            //outResult.resize();
        }
    }
}