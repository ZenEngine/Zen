#include <ZnCore/Misc/Path.h>
#include <ZnIo/IoTypes.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/FileIoQueue.h>

#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Tasks/ThreadPool.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <gtest/gtest.h>

#include <array>
#include <cstddef>
#include <ZnCore/Containers/Span.h>
#include <memory>

namespace
{
	zen::Path MakeTestFile(
		zen::IFileProvider& files,
		zen::PathView name,
		zen::Span<const std::byte> contents)
	{
		const zen::Path directory{ zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"IoTests") };
		EXPECT_TRUE(files.MakeDirectoryTree(directory));

		const zen::Path path{ zen::PathOps::Combine(directory, name) };
		std::unique_ptr<zen::IFileHandle> file{ files.OpenWrite(path) };
		EXPECT_TRUE(file);
		EXPECT_TRUE(file->Write(contents));
		EXPECT_TRUE(file->Flush());
		return path;
	}

	template<size_t N>
	std::array<std::byte, N - 1> ToBytes(const char (&text)[N])
	{
		std::array<std::byte, N - 1> bytes{};
		for (size_t i{ 0 }; i < N - 1; ++i)
		{
			bytes[i] = static_cast<std::byte>(text[i]);
		}
		return bytes;
	}
}

TEST(FileIoQueueTest, ReportsWorkerThreadFallbackCapabilities)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 2,
		.debugName = u8"FileIoQueueTest" } };
	zen::FileIoQueue queue{ zen::FileIoQueueDesc{ .workerPool = &workers } };
	const zen::IoCapabilities& capabilities{ queue.GetCapabilities() };

	EXPECT_EQ(capabilities.backend, zen::IoBackendKind::WorkerThreadFileSystem);
	EXPECT_EQ(capabilities.maxInFlightRequests, 2u);
	EXPECT_EQ(capabilities.pageCacheGranularity, 256u * 1024u);
	EXPECT_EQ(capabilities.preferredReadSize, 256u * 1024u);
	EXPECT_FALSE(capabilities.supportsDirectStorage);
	EXPECT_FALSE(capabilities.supportsGpuDestination);
	EXPECT_FALSE(capabilities.supportsGpuDecompression);
}

TEST(FileIoQueueTest, ReadsRequestedOffsetIntoCpuMemory)
{
	zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
	const std::array<std::byte, 16> contents{ ToBytes("0123456789abcdef") };
	const zen::Path path{ MakeTestFile(files, u8"Offset.bin", contents) };

	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"FileIoQueueTest" } };
	zen::FileIoQueue queue{ zen::FileIoQueueDesc{ .workerPool = &workers, .fileProvider = &files } };
	std::array<std::byte, 4> output{};
	const zen::IoRequestHandle handle{ queue.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 4,
			.sizeInBytes = output.size() },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	handle.Wait();

	EXPECT_EQ(handle.GetStatus(), zen::IoRequestStatus::Completed);
	const zen::IoResult result{ handle.GetResult() };
	EXPECT_TRUE(result.Succeeded());
	EXPECT_EQ(result.bytesRead, output.size());
	EXPECT_EQ(output, ToBytes("4567"));
}

TEST(FileIoQueueTest, FailsWhenDestinationIsTooSmall)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"FileIoQueueTest" } };
	zen::FileIoQueue queue{ zen::FileIoQueueDesc{ .workerPool = &workers } };
	std::array<std::byte, 2> output{};
	const zen::IoRequestHandle handle{ queue.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = u8"Missing.bin",
			.offset = 0,
			.sizeInBytes = 4 },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	EXPECT_TRUE(handle.IsComplete());
	EXPECT_EQ(handle.GetStatus(), zen::IoRequestStatus::Failed);
	EXPECT_EQ(handle.GetResult().code, zen::IoResultCode::InvalidRequest);
}

TEST(FileIoQueueTest, FailsWhenFileDoesNotExist)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"FileIoQueueTest" } };
	zen::FileIoQueue queue{ zen::FileIoQueueDesc{ .workerPool = &workers } };
	std::array<std::byte, 4> output{};
	const zen::Path path{ zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"IoTests/DefinitelyMissing.bin") };
	const zen::IoRequestHandle handle{ queue.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 0,
			.sizeInBytes = output.size() },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	handle.Wait();

	EXPECT_EQ(handle.GetStatus(), zen::IoRequestStatus::Failed);
	EXPECT_EQ(handle.GetResult().code, zen::IoResultCode::FileOpenFailed);
}

TEST(FileIoQueueTest, HandlesMultipleIndependentReads)
{
	zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
	const std::array<std::byte, 16> contents{ ToBytes("abcdefghijklmnop") };
	const zen::Path path{ MakeTestFile(files, u8"Multiple.bin", contents) };

	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 2,
		.debugName = u8"FileIoQueueTest" } };
	zen::FileIoQueue queue{ zen::FileIoQueueDesc{ .workerPool = &workers, .fileProvider = &files } };
	std::array<std::byte, 3> first{};
	std::array<std::byte, 3> second{};

	const zen::IoRequestHandle firstHandle{ queue.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 1,
			.sizeInBytes = first.size() },
		.destination = zen::IoDestination{
			.cpuAddress = first.data(),
			.sizeInBytes = first.size() } }) };
	const zen::IoRequestHandle secondHandle{ queue.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 8,
			.sizeInBytes = second.size() },
		.destination = zen::IoDestination{
			.cpuAddress = second.data(),
			.sizeInBytes = second.size() } }) };

	firstHandle.Wait();
	secondHandle.Wait();

	EXPECT_TRUE(firstHandle.GetResult().Succeeded());
	EXPECT_TRUE(secondHandle.GetResult().Succeeded());
	EXPECT_EQ(first, ToBytes("bcd"));
	EXPECT_EQ(second, ToBytes("ijk"));
}
