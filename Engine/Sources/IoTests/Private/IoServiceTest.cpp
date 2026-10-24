#include <ZnCore/Misc/Path.h>
#include <ZnIo/IoTypes.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/IoService.h>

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
	zen::Path MakeIoServiceTestFile(
		zen::IFileProvider& files,
		zen::PathView name,
		zen::Span<const std::byte> contents)
	{
		const zen::Path directory{ zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"IoServiceTests") };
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

TEST(IoServiceTest, AutoSelectsWorkerThreadFallbackForNow)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 2,
		.debugName = u8"IoServiceTest" } };
	zen::IoService service{ zen::IoServiceDesc{
		.backendPreference = zen::IoBackendPreference::Auto,
		.ioWorkerPool = &workers } };

	const zen::IoCapabilities& capabilities{ service.GetCapabilities() };
	EXPECT_EQ(capabilities.backend, zen::IoBackendKind::WorkerThreadFileSystem);
	EXPECT_EQ(capabilities.maxInFlightRequests, 2u);
	EXPECT_FALSE(capabilities.supportsDirectStorage);
}

TEST(IoServiceTest, DirectStoragePreferenceFallsBackUntilBackendExists)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"IoServiceTest" } };
	zen::IoService service{ zen::IoServiceDesc{
		.backendPreference = zen::IoBackendPreference::DirectStorage,
		.ioWorkerPool = &workers } };

	const zen::IoCapabilities& capabilities{ service.GetCapabilities() };
	EXPECT_EQ(capabilities.backend, zen::IoBackendKind::WorkerThreadFileSystem);
	EXPECT_FALSE(capabilities.supportsDirectStorage);
}

TEST(IoServiceTest, ReadsThroughSelectedBackend)
{
	zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
	const std::array<std::byte, 10> contents{ ToBytes("asset-data") };
	const zen::Path path{ MakeIoServiceTestFile(files, u8"Asset.bin", contents) };

	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"IoServiceTest" } };
	zen::IoService service{ zen::IoServiceDesc{
		.backendPreference = zen::IoBackendPreference::Auto,
		.ioWorkerPool = &workers,
		.fileProvider = &files } };

	std::array<std::byte, 4> output{};
	const zen::IoRequestHandle handle{ service.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 6,
			.sizeInBytes = output.size() },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	handle.Wait();

	EXPECT_EQ(handle.GetStatus(), zen::IoRequestStatus::Completed);
	EXPECT_TRUE(handle.GetResult().Succeeded());
	EXPECT_EQ(output, ToBytes("data"));
}
