#include <ZnCore/Io/FileHelper.h>
#include <ZnCore/Io/FileProviderManager.h>
#include <ZnFileSystem/IFileProvider.h>
//#include <ZnSerialization/InputFileArchive.h>
#include <memory>
#include <stdexcept>

namespace zen
{
    namespace FileHelper
    {
        void ReadFileAsBytes(const char8_t* filename, std::vector<std::byte>& outResult)
        {
            // TODO: Implement this function properly
            // Current implementation is incomplete and should not be used
            throw std::runtime_error("ReadFileAsBytes is not implemented yet");
            
            //IFileHandle* fileHandle{ FileProviderManager().GetInstance().GetPhysicalFileProvider().OpenRead(filename) };
            //InputFileArchive ar{ fileHandle, fileHandle->Size() };
            //outResult.resize();
        }
    }
}