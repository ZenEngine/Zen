#include <ZnCore/Io/FileManager.h>
#include <ZnFileSystem/BufferedArchiveReader.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

namespace zen
{
	std::unique_ptr<Archive> FileManager::CreateFileReader(const char8_t* fileName)
	{
		std::unique_ptr<IFileHandle> fileHandle{ GetLowLevel().OpenRead(fileName) };
		const int64_t fileSize{ fileHandle->Size() };
		return std::make_unique<BasicArchiveReader>(std::move(fileHandle), fileSize);
	}

	IFileManager& IFileManager::GetInstance()
	{
		static FileManager s_instance{};
		return s_instance;
	}
}
