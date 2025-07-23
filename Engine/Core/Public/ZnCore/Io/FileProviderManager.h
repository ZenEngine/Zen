#pragma once

namespace zen
{
	class IFileProvider;
	class FileProviderManager final
	{
	public:
		FileProviderManager(const FileProviderManager&) = delete; 
		FileProviderManager& operator=(const FileProviderManager&) = delete;
		FileProviderManager(FileProviderManager&&) = delete;
		FileProviderManager& operator=(FileProviderManager&&) = delete;

		IFileProvider& GetFileProvider();

		static FileProviderManager& GetInstance();

	private:
		FileProviderManager() = default;
		IFileProvider* _fileProvider{ nullptr };
	};
}