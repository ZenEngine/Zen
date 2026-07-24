#include <ZnFileSystem/Archive.h>
#include <ZnCore/Containers/Span.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <cstdint>
#include <memory>
#include <cstddef>
#include <optional>
#include <vector>
#include <cstring>
#include <utility>

namespace zen
{
	namespace
	{
		// "ZNBA" (Zen Binary Archive)
		constexpr uint32_t ArchiveMagic{ 0x41424E5Au };

		struct ArchiveFileHeader final
		{
			uint32_t magic{ ArchiveMagic };
			uint32_t version{ 0 };
		};
	}

	bool SaveArchiveToFile(const BinaryWriter& writer, const char8_t* path)
	{
		if (writer.HasError())
		{
			return false;
		}

		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}

		const ArchiveFileHeader header{ .magic = ArchiveMagic, .version = writer.GetVersion() };
		if (!file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(&header), sizeof(header) }))
		{
			return false;
		}

		const zen::Span<const std::byte> payload{ writer.GetData() };
		if (!payload.empty() && !file->Write(payload))
		{
			return false;
		}

		return true;
	}

	std::optional<BinaryReader> LoadArchiveFromFile(const char8_t* path)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return std::nullopt;
		}

		const int64_t fileSize{ file->Size() };
		if (fileSize < static_cast<int64_t>(sizeof(ArchiveFileHeader)))
		{
			return std::nullopt;
		}

		std::vector<std::byte> data(static_cast<size_t>(fileSize));
		if (!file->ReadExactly(data))
		{
			return std::nullopt;
		}

		ArchiveFileHeader header{};
		std::memcpy(&header, data.data(), sizeof(header));
		if (header.magic != ArchiveMagic)
		{
			return std::nullopt;
		}

		return BinaryReader{ std::move(data), sizeof(ArchiveFileHeader), header.version };
	}
}
