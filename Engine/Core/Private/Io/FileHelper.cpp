#include <ZnCore/Io/FileHelper.h>
//#include <ZnFileSystem/FileProviderManager.h>
#include <ZnFileSystem/IFileProvider.h>
//#include <ZnSerialization/InputFileArchive.h>
#include <memory>

namespace zen
{
    namespace FileHelper
    {
        void ReadFileAsBytes(StringView filename, std::vector<std::byte>& outResult)
        {
            //IFileHandle* fileHandle{ FileProviderManager().Get().GetPhysicalFileProvider().OpenRead(filename) };
            //InputFileArchive ar{ fileHandle, fileHandle->Size() };
            //outResult.resize();
        }
    }
}