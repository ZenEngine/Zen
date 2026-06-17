#pragma once

#include <ZnIo/IoApi.h>

#include <ZnCore/Misc/Path.h>

#include <cstddef>
#include <cstdint>

namespace zen
{
	enum class IoBackendKind : uint8_t
	{
		WorkerThreadFileSystem,
		DirectStorageCpu,
		DirectStorageGpu
	};

	enum class IoBackendPreference : uint8_t
	{
		Auto,
		WorkerThreadFileSystem,
		DirectStorage
	};

	enum class IoPriority : uint8_t
	{
		Low,
		Normal,
		High,
		Critical
	};

	enum class IoDestinationType : uint8_t
	{
		CpuMemory
	};

	enum class IoRequestStatus : uint8_t
	{
		Pending,
		Running,
		Completed,
		Failed,
		Cancelled
	};

	enum class IoResultCode : uint8_t
	{
		Success,
		Cancelled,
		InvalidRequest,
		FileOpenFailed,
		SeekFailed,
		ReadFailed
	};

	struct IoCapabilities final
	{
		IoBackendKind backend{ IoBackendKind::WorkerThreadFileSystem };
		uint64_t pageCacheGranularity{ 256u * 1024u };
		uint64_t preferredReadSize{ 256u * 1024u };
		uint32_t maxInFlightRequests{ 1 };
		bool supportsDirectStorage{ false };
		bool supportsGpuDestination{ false };
		bool supportsGpuDecompression{ false };
	};

	struct IoSource final
	{
		Path path{};
		uint64_t offset{ 0 };
		uint64_t sizeInBytes{ 0 };
	};

	struct IoDestination final
	{
		IoDestinationType type{ IoDestinationType::CpuMemory };
		void* cpuAddress{ nullptr };
		uint64_t sizeInBytes{ 0 };
	};

	struct IoRequest final
	{
		IoSource source{};
		IoDestination destination{};
		IoPriority priority{ IoPriority::Normal };
	};

	struct IoResult final
	{
		IoResultCode code{ IoResultCode::Success };
		uint64_t bytesRead{ 0 };

		[[nodiscard]] bool Succeeded() const noexcept
		{
			return code == IoResultCode::Success;
		}
	};
}
