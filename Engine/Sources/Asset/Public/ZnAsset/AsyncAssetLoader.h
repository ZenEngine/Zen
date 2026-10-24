#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnFileSystem/DirectStorageCapabilities.h>
#include <ZnCore/Misc/Path.h>
#include <ZnCore/Strings/String.h>

#include <coroutine>
#include <cstddef>
#include <cstdint>
#include <limits>
#include <memory>
#include <span>
#include <vector>

namespace zen
{
	class IFileProvider;
	class IoService;

	enum class AsyncStorageBackendKind : uint8_t
	{
		SystemFile,
		DirectStorage,
	};

	enum class AssetStreamPriority : uint8_t
	{
		Low,
		Normal,
		High,
	};

	inline constexpr uint64_t kReadToEnd{ (std::numeric_limits<uint64_t>::max)() };

	struct AssetStreamChunkRequest final
	{
		Path path{};
		uint64_t offset{};
		uint64_t size{ kReadToEnd };
		AssetStreamPriority priority{ AssetStreamPriority::Normal };
		String debugName{};
	};

	struct AsyncReadResult final
	{
		bool success{};
		AssetStreamChunkRequest request{};
		std::vector<std::byte> data{};
		String error{};
	};

	class ZNASSET_API AsyncReadHandle final
	{
	public:
		AsyncReadHandle() = default;

		[[nodiscard]] bool IsValid() const noexcept;
		[[nodiscard]] bool IsComplete() const noexcept;
		void Wait() const;

		[[nodiscard]] const AsyncReadResult& GetResult() const;

		struct ZNASSET_API Awaiter final
		{
			AsyncReadHandle* handle{};

			[[nodiscard]] bool await_ready() const noexcept;
			[[nodiscard]] bool await_suspend(std::coroutine_handle<> continuation) noexcept;
			[[nodiscard]] AsyncReadResult await_resume();
		};

		[[nodiscard]] Awaiter operator co_await() noexcept;

	private:
		struct State;

		explicit AsyncReadHandle(std::shared_ptr<State> state) noexcept;

		std::shared_ptr<State> _state{};

		friend class AsyncAssetLoader;
		friend class SystemAsyncStorageBackend;
	};

	class ZNASSET_API IAsyncStorageBackend
	{
	public:
		virtual ~IAsyncStorageBackend() = default;

		[[nodiscard]] virtual AsyncStorageBackendKind GetKind() const noexcept = 0;
		[[nodiscard]] virtual DirectStorageCapabilities GetDirectStorageCapabilities() const = 0;
		[[nodiscard]] virtual AsyncReadHandle Read(const AssetStreamChunkRequest& request) = 0;
	};

	class ZNASSET_API SystemAsyncStorageBackend final : public IAsyncStorageBackend
	{
	public:
		SystemAsyncStorageBackend(IoService& io, IFileProvider& files) noexcept;

		[[nodiscard]] AsyncStorageBackendKind GetKind() const noexcept override;
		[[nodiscard]] DirectStorageCapabilities GetDirectStorageCapabilities() const override;
		[[nodiscard]] AsyncReadHandle Read(const AssetStreamChunkRequest& request) override;

	private:
		IoService* _io{};
		IFileProvider* _files{};
	};

	struct AsyncAssetLoaderDesc final
	{
		IoService* io{};
		IFileProvider* files{};
		std::unique_ptr<IAsyncStorageBackend> backend{};
	};

	class ZNASSET_API AsyncAssetLoader final
	{
	public:
		explicit AsyncAssetLoader(AsyncAssetLoaderDesc desc);
		~AsyncAssetLoader();

		AsyncAssetLoader(const AsyncAssetLoader&) = delete;
		AsyncAssetLoader& operator=(const AsyncAssetLoader&) = delete;

		[[nodiscard]] AsyncStorageBackendKind GetBackendKind() const noexcept;
		[[nodiscard]] DirectStorageCapabilities GetDirectStorageCapabilities() const;

		[[nodiscard]] AsyncReadHandle LoadFileAsync(PathView path, AssetStreamPriority priority = AssetStreamPriority::Normal, StringView debugName = {});
		[[nodiscard]] AsyncReadHandle LoadChunkAsync(const AssetStreamChunkRequest& request);

	private:
		std::unique_ptr<IAsyncStorageBackend> _backend{};
	};

	[[nodiscard]] ZNASSET_API std::unique_ptr<IAsyncStorageBackend> CreateDefaultAsyncStorageBackend(IoService& io, IFileProvider& files);
}
