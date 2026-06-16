#pragma once
#include <ZnFileSystem/FileSystemApi.h>
#include <ZnCore/Strings/String.h>

namespace zen
{
	enum class DirectStorageSupportStatus : uint8_t
	{
		Unavailable,
		Available,
	};

	struct DirectStorageCapabilities
	{
		DirectStorageSupportStatus status{ DirectStorageSupportStatus::Unavailable };
		bool backendCompiledIn{};
		bool runtimeAvailable{};
		bool factoryAvailable{};
		bool gpuDecompressionAvailable{};
		String reason{};

		[[nodiscard]] bool IsAvailable() const noexcept
		{
			return status == DirectStorageSupportStatus::Available;
		}
	};

	[[nodiscard]] ZNFILESYSTEM_API DirectStorageCapabilities QueryDirectStorageCapabilities();
}
