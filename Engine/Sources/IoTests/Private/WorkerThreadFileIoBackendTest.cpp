#include <ZnCore/Misc/Path.h>
#include <ZnIo/IoTypes.h>
#include <ZnIo/IoRequestHandle.h>
#include <ZnIo/WorkerThreadFileIoBackend.h>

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
	zen::Path MakeWorkerBackendTestFile(
		zen::IFileProvider& files,
		zen::PathView name,
		zen::Span<const std::byte> contents)
	{
		const zen::Path directory{ zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"WorkerThreadFileIoBackendTests") };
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

TEST(WorkerThreadFileIoBackendTest, ReportsFallbackBackendCapabilities)
{
	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 2,
		.debugName = u8"WorkerThreadFileIoBackendTest" } };
	zen::WorkerThreadFileIoBackend backend{ zen::WorkerThreadFileIoBackendDesc{ .workerPool = &workers } };
	const zen::IoCapabilities& capabilities{ backend.GetCapabilities() };

	EXPECT_EQ(capabilities.backend, zen::IoBackendKind::WorkerThreadFileSystem);
	EXPECT_EQ(capabilities.maxInFlightRequests, 2u);
	EXPECT_FALSE(capabilities.supportsDirectStorage);
	EXPECT_FALSE(capabilities.supportsGpuDestination);
}

TEST(WorkerThreadFileIoBackendTest, RequiresInjectedThreadPool)
{
	zen::WorkerThreadFileIoBackend backend{ zen::WorkerThreadFileIoBackendDesc{} };
	std::array<std::byte, 1> output{};
	const zen::IoRequestHandle handle{ backend.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = u8"Unused.bin",
			.sizeInBytes = output.size() },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	EXPECT_TRUE(handle.IsComplete());
	EXPECT_EQ(handle.GetStatus(), zen::IoRequestStatus::Failed);
	EXPECT_EQ(handle.GetResult().code, zen::IoResultCode::InvalidRequest);
	EXPECT_EQ(backend.GetCapabilities().maxInFlightRequests, 0u);
}

TEST(WorkerThreadFileIoBackendTest, ReadsRequestedRange)
{
	zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
	const std::array<std::byte, 12> contents{ ToBytes("hello world!") };
	const zen::Path path{ MakeWorkerBackendTestFile(files, u8"Range.bin", contents) };

	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"WorkerThreadFileIoBackendTest" } };
	zen::WorkerThreadFileIoBackend backend{ zen::WorkerThreadFileIoBackendDesc{
		.workerPool = &workers,
		.fileProvider = &files } };
	std::array<std::byte, 5> output{};
	const zen::IoRequestHandle handle{ backend.Read(zen::IoRequest{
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
	EXPECT_EQ(output, ToBytes("world"));
}

TEST(WorkerThreadFileIoBackendTest, UsesInjectedThreadPool)
{
	zen::IFileProvider& files{ zen::IFileProvider::GetPhysicalProvider() };
	const std::array<std::byte, 9> contents{ ToBytes("injected!") };
	const zen::Path path{ MakeWorkerBackendTestFile(files, u8"Injected.bin", contents) };

	zen::ThreadPool workers{ zen::ThreadPoolDesc{
		.workerCount = 1,
		.debugName = u8"IoBackendInjectedPool" } };
	zen::WorkerThreadFileIoBackend backend{ zen::WorkerThreadFileIoBackendDesc{
		.workerPool = &workers,
		.fileProvider = &files } };

	std::array<std::byte, 8> output{};
	const zen::IoRequestHandle handle{ backend.Read(zen::IoRequest{
		.source = zen::IoSource{
			.path = path,
			.offset = 0,
			.sizeInBytes = output.size() },
		.destination = zen::IoDestination{
			.cpuAddress = output.data(),
			.sizeInBytes = output.size() } }) };

	handle.Wait();

	EXPECT_EQ(backend.GetCapabilities().maxInFlightRequests, 1u);
	EXPECT_TRUE(handle.GetResult().Succeeded());
	EXPECT_EQ(output, ToBytes("injected"));
}
