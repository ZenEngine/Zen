#pragma once
#include "IFileManager.h"
#include "FileProviderManager.h"

namespace zen
{
	class IFileProvider;
	class InputFileStream;
	class FileManager : public IFileManager
	{
	public:
		std::unique_ptr<InputFileStream> CreateFileReader(const char8_t* fileName) override;

	private:
		IFileProvider& GetLowLevel()
		{
			return FileProviderManager::GetInstance().GetFileProvider();
		}
	};
}