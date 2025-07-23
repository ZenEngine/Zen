#include <ZnCore/Io/FileProviderManager.h>
#include <ZnFileSystem/IFileProvider.h>

namespace zen
{
	IFileProvider& FileProviderManager::GetFileProvider()
	{
		if (_fileProvider == nullptr)
		{
			_fileProvider = &IFileProvider::GetPhysicalProvider();
		}
		return *_fileProvider;
	}

	FileProviderManager& FileProviderManager::GetInstance()
	{
		static FileProviderManager s_instance{};
		return s_instance;
	}
}