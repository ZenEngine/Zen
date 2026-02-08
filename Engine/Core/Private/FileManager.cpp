#include <ZnCore/Io/FileManager.h>
#include <ZnCore/Io/InputFileStream.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

namespace zen
{
	std::unique_ptr<InputFileStream> FileManager::CreateFileReader(const char8_t* fileName)
	{
		std::unique_ptr<IFileHandle> fileHandle{ GetLowLevel().OpenRead(fileName) };
		if (fileHandle)
		{
			const int64_t fileSize{ fileHandle->Size() };
			return std::make_unique<InputFileStream>(std::move(fileHandle), fileSize);
		}
		else
		{
			return nullptr;
		}
	}

	IFileManager& IFileManager::GetInstance()
	{
		static FileManager s_instance{};
		return s_instance;
	}
}
