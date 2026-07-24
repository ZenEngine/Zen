#include <ZnCore/Misc/Path.h>
#include <ZnFileSystem/FileLogSink.h>

#include <ZnCore/Logging/Log.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>

#include <cstddef>
#include <ZnCore/Containers/Span.h>
#include <memory>

namespace zen
{
	class FileLogSink::Impl final
	{
	public:
		explicit Impl(const PathView path)
		{
			IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
			const Path directory{ PathOps::Parent(path) };
			if (directory.empty() || files.MakeDirectoryTree(directory))
			{
				_file = files.OpenWrite(path);
			}

			if (_file)
			{
				Logger::SetExternalSink(&Write, this);
			}
		}

		~Impl()
		{
			if (_file)
			{
				Logger::SetExternalSink(nullptr);
				_file->Flush();
			}
		}

		[[nodiscard]] bool IsOpen() const noexcept
		{
			return _file != nullptr;
		}

	private:
		static void Write(const char* data, const size_t length, void* context) noexcept
		{
			auto& self = *static_cast<Impl*>(context);
			const auto bytes = zen::Span<const std::byte>{
				reinterpret_cast<const std::byte*>(data),
				length
			};
			self._file->Write(bytes);
		}

		std::unique_ptr<IFileHandle> _file;
	};

	FileLogSink::FileLogSink(const PathView path)
		: _impl{ std::make_unique<Impl>(path) }
	{
	}

	FileLogSink::~FileLogSink() = default;

	bool FileLogSink::IsOpen() const noexcept
	{
		return _impl->IsOpen();
	}
}
