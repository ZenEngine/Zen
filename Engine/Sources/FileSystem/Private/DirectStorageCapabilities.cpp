#include <ZnFileSystem/DirectStorageCapabilities.h>

namespace zen
{
	DirectStorageCapabilities QueryDirectStorageCapabilities()
	{
		DirectStorageCapabilities capabilities{};
		capabilities.reason = u8"DirectStorage backend is not compiled into this FileSystem build.";
		return capabilities;
	}
}
