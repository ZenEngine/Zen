#include <ZnCore/Strings/String.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Paths.h>
#include <ZnCore/Tasks/ThreadPool.h>
#include <ZnAsset/AsyncAssetLoader.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <ZnIo/IoService.h>

#include <exception>
#include <cstddef>
#include <gtest/gtest.h>

#include <atomic>
#include <chrono>
#include <coroutine>
#include <cstring>
#include <memory>
#include <thread>
#include <vector>
#include <utility>

namespace
{
	struct FireAndForget final
	{
		struct promise_type final
		{
			[[nodiscard]] FireAndForget get_return_object() noexcept { return {}; }
			[[nodiscard]] std::suspend_never initial_suspend() noexcept { return {}; }
			[[nodiscard]] std::suspend_never final_suspend() noexcept { return {}; }
			void return_void() noexcept {}
			void unhandled_exception() noexcept { std::terminate(); }
		};
	};

	zen::Path MakeTestPath(zen::StringView fileName)
	{
		zen::Path directory{ zen::PathOps::Combine(zen::Paths::SavedDirectory(), u8"AsyncAssetLoaderTests") };
		EXPECT_TRUE(zen::IFileProvider::GetPhysicalProvider().MakeDirectoryTree(directory));
		return zen::PathOps::Combine(directory, fileName);
	}

	void WriteTestFile(zen::PathView path, const char* bytes)
	{
		std::unique_ptr<zen::IFileHandle> file{ zen::IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		ASSERT_TRUE(file);
		const size_t byteCount{ std::strlen(bytes) };
		ASSERT_TRUE(file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(bytes), byteCount }));
		ASSERT_TRUE(file->Flush());
	}

	FireAndForget AwaitRead(
		zen::AsyncReadHandle handle,
		std::atomic<bool>& completed,
		std::vector<std::byte>& outData)
	{
		zen::AsyncReadResult result{ co_await handle };
		outData = std::move(result.data);
		completed.store(result.success, std::memory_order::release);
	}

	TEST(AsyncAssetLoaderTest, LoadFileAsyncReadsWholeFile)
	{
		const zen::Path path{ MakeTestPath(u8"whole.bin") };
		WriteTestFile(path, "abcdefgh");

		zen::ThreadPool workers{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"AsyncAssetLoaderTest" } };
		zen::IoService io{ zen::IoServiceDesc{ .ioWorkerPool = &workers } };
		zen::AsyncAssetLoader loader{ zen::AsyncAssetLoaderDesc{ .io = &io } };

		zen::AsyncReadHandle handle{ loader.LoadFileAsync(path, zen::AssetStreamPriority::Normal, u8"WholeFile") };
		handle.Wait();

		const zen::AsyncReadResult& result{ handle.GetResult() };
		ASSERT_TRUE(result.success) << reinterpret_cast<const char*>(result.error.c_str());
		ASSERT_EQ(result.data.size(), 8u);
		EXPECT_EQ(std::memcmp(result.data.data(), "abcdefgh", 8), 0);
		EXPECT_EQ(result.request.offset, 0u);
		EXPECT_EQ(result.request.size, zen::kReadToEnd);
		EXPECT_EQ(loader.GetBackendKind(), zen::AsyncStorageBackendKind::SystemFile);
	}

	TEST(AsyncAssetLoaderTest, LoadChunkAsyncReadsRequestedStreamingRange)
	{
		const zen::Path path{ MakeTestPath(u8"chunk.bin") };
		WriteTestFile(path, "0123456789");

		zen::ThreadPool workers{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"AsyncAssetLoaderTest" } };
		zen::IoService io{ zen::IoServiceDesc{ .ioWorkerPool = &workers } };
		zen::AsyncAssetLoader loader{ zen::AsyncAssetLoaderDesc{ .io = &io } };

		zen::AssetStreamChunkRequest request{};
		request.path = path;
		request.offset = 3;
		request.size = 4;
		request.priority = zen::AssetStreamPriority::High;
		request.debugName = u8"MeshLodChunk";

		zen::AsyncReadHandle handle{ loader.LoadChunkAsync(request) };
		handle.Wait();

		const zen::AsyncReadResult& result{ handle.GetResult() };
		ASSERT_TRUE(result.success) << reinterpret_cast<const char*>(result.error.c_str());
		ASSERT_EQ(result.data.size(), 4u);
		EXPECT_EQ(std::memcmp(result.data.data(), "3456", 4), 0);
		EXPECT_EQ(result.request.priority, zen::AssetStreamPriority::High);
		EXPECT_EQ(result.request.debugName, zen::StringView{ u8"MeshLodChunk" });
	}

	TEST(AsyncAssetLoaderTest, LoadChunkAsyncRejectsOutOfRangeRequest)
	{
		const zen::Path path{ MakeTestPath(u8"out_of_range.bin") };
		WriteTestFile(path, "abc");

		zen::ThreadPool workers{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"AsyncAssetLoaderTest" } };
		zen::IoService io{ zen::IoServiceDesc{ .ioWorkerPool = &workers } };
		zen::AsyncAssetLoader loader{ zen::AsyncAssetLoaderDesc{ .io = &io } };

		zen::AssetStreamChunkRequest request{};
		request.path = path;
		request.offset = 2;
		request.size = 4;

		zen::AsyncReadHandle handle{ loader.LoadChunkAsync(request) };
		handle.Wait();

		const zen::AsyncReadResult& result{ handle.GetResult() };
		EXPECT_FALSE(result.success);
		EXPECT_FALSE(result.error.IsEmpty());
		EXPECT_TRUE(result.data.empty());
	}

	TEST(AsyncAssetLoaderTest, AsyncReadHandleCanBeAwaited)
	{
		const zen::Path path{ MakeTestPath(u8"await.bin") };
		WriteTestFile(path, "awaited");

		zen::ThreadPool workers{ zen::ThreadPoolDesc{ .workerCount = 1, .debugName = u8"AsyncAssetLoaderTest" } };
		zen::IoService io{ zen::IoServiceDesc{ .ioWorkerPool = &workers } };
		zen::AsyncAssetLoader loader{ zen::AsyncAssetLoaderDesc{ .io = &io } };

		std::atomic<bool> completed{ false };
		std::vector<std::byte> data{};
		AwaitRead(loader.LoadFileAsync(path, zen::AssetStreamPriority::Normal, u8"AwaitFile"), completed, data);

		const auto deadline{ std::chrono::steady_clock::now() + std::chrono::seconds{ 2 } };
		while (!completed.load(std::memory_order::acquire) && std::chrono::steady_clock::now() < deadline)
		{
			std::this_thread::sleep_for(std::chrono::milliseconds{ 1 });
		}

		ASSERT_TRUE(completed.load(std::memory_order::acquire));
		ASSERT_EQ(data.size(), 7u);
		EXPECT_EQ(std::memcmp(data.data(), "awaited", 7), 0);
	}
}
