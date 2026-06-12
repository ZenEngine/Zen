#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <span>

namespace zen
{
	namespace
	{
		class FileReaderArchive final : public Archive
		{
		public:
			explicit FileReaderArchive(std::unique_ptr<IFileHandle> file)
				: Archive(/*isLoading=*/ true)
				, _file{ std::move(file) }
			{
			}

			void Serialize(void* data, uint64_t sizeInBytes) override
			{
				if (HasError() || sizeInBytes == 0)
				{
					return;
				}
				if (!_file->ReadExactly(std::span<std::byte>{ static_cast<std::byte*>(data), sizeInBytes }))
				{
					SetError();
				}
			}

		private:
			std::unique_ptr<IFileHandle> _file;
		};

		class FileWriterArchive final : public Archive
		{
		public:
			explicit FileWriterArchive(std::unique_ptr<IFileHandle> file)
				: Archive(/*isLoading=*/ false)
				, _file{ std::move(file) }
			{
			}

			void Serialize(void* data, uint64_t sizeInBytes) override
			{
				if (HasError() || sizeInBytes == 0)
				{
					return;
				}
				if (!_file->Write(std::span<const std::byte>{ static_cast<const std::byte*>(data), sizeInBytes }))
				{
					SetError();
				}
			}

		private:
			std::unique_ptr<IFileHandle> _file;
		};
	}

	std::unique_ptr<Archive> CreateFileReader(const char8_t* path)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return nullptr;
		}
		return std::make_unique<FileReaderArchive>(std::move(file));
	}

	std::unique_ptr<Archive> CreateFileWriter(const char8_t* path)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return nullptr;
		}
		return std::make_unique<FileWriterArchive>(std::move(file));
	}
}
