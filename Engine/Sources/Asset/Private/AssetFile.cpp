#include <ZnAsset/AssetFile.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <cstring>

// ZNAS v1。レイアウトは C# `ZenEditor.Core/Assets/AssetFile.cs` と完全一致(little-endian・固定幅)。
namespace zen
{
	namespace
	{
		constexpr uint32_t Magic{ 0x53414E5Au }; // "ZNAS"
		constexpr uint32_t FormatVersion{ 1 };
		constexpr int EnvelopeSize{ 112 };
		constexpr int SectionEntrySize{ 32 };
		constexpr int DiskChunkSize{ 48 };
		constexpr int GuidSize{ 16 };
		constexpr uint32_t FlagHasBulk{ 1u << 0 };

		void PutU16(std::byte* p, uint16_t v) { p[0] = std::byte(v & 0xFF); p[1] = std::byte((v >> 8) & 0xFF); }
		void PutU32(std::byte* p, uint32_t v) { for (int i = 0; i < 4; ++i) { p[i] = std::byte((v >> (8 * i)) & 0xFF); } }
		void PutU64(std::byte* p, uint64_t v) { for (int i = 0; i < 8; ++i) { p[i] = std::byte((v >> (8 * i)) & 0xFF); } }
		[[nodiscard]] uint32_t GetU32(const std::byte* p) { uint32_t v = 0; for (int i = 0; i < 4; ++i) { v |= uint32_t(p[i]) << (8 * i); } return v; }
		[[nodiscard]] uint64_t GetU64(const std::byte* p) { uint64_t v = 0; for (int i = 0; i < 8; ++i) { v |= uint64_t(p[i]) << (8 * i); } return v; }

		[[nodiscard]] bool ReadAt(IFileHandle& file, std::byte* dst, size_t size, int64_t offset)
		{
			return file.Seek(offset) && file.ReadExactly(zen::Span<std::byte>{ dst, size });
		}
	}

	bool SaveAssetFile(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload, Span<const Span<const std::byte>> bulk)
	{
		if (!header.assetGuid.IsValid())
		{
			return false;
		}

		const size_t importCount{ header.imports.size() };
		const size_t softCount{ header.softReferences.size() };
		const size_t bulkCount{ bulk.size() };
		const bool hasBulk{ bulkCount > 0 };

		// 出現するセクション(順序: Imports → SoftRefs → BulkIndex → Payload)。Debug/Thumbnail はランタイム writer では出さない。
		uint32_t sectionCount{ 1 }; // Payload は常に存在
		if (importCount > 0) { ++sectionCount; }
		if (softCount > 0) { ++sectionCount; }
		if (hasBulk) { ++sectionCount; }

		const uint32_t headerSize{ static_cast<uint32_t>(EnvelopeSize + static_cast<int>(sectionCount) * SectionEntrySize) };

		// payload(props)直後から bulk を連結する。bulkChunks に offset を焼く。
		const uint64_t importBytes{ static_cast<uint64_t>(importCount) * GuidSize };
		const uint64_t softBytes{ static_cast<uint64_t>(softCount) * GuidSize };
		const uint64_t bulkIndexBytes{ static_cast<uint64_t>(bulkCount) * DiskChunkSize };
		const uint64_t payloadOffset{ headerSize + importBytes + softBytes + bulkIndexBytes };

		header.bulkChunks.clear();
		header.bulkChunks.resize(bulkCount);
		uint64_t bulkCursor{ payloadOffset + payload.size() };
		for (size_t i = 0; i < bulkCount; ++i)
		{
			header.bulkChunks[i] = BulkChunkRef{
				.kind = BulkChunkKind::InlineOffset,
				.codec = AssetCodec::None,
				.rawSize = static_cast<uint64_t>(bulk[i].size()),
				.offset = bulkCursor,
				.size = static_cast<uint64_t>(bulk[i].size()),
			};
			bulkCursor += bulk[i].size();
		}

		// エンベロープ + ディレクトリを1バッファに詰める。
		std::vector<std::byte> head(headerSize, std::byte{ 0 });
		PutU32(head.data() + 0, Magic);
		PutU32(head.data() + 4, FormatVersion);
		PutU32(head.data() + 8, hasBulk ? FlagHasBulk : 0u);
		PutU32(head.data() + 12, headerSize);
		std::memcpy(head.data() + 16, &header.assetGuid, GuidSize); // AssetId(Low,High) と同一 16B
		PutU32(head.data() + 32, header.assetTypeId);
		PutU32(head.data() + 36, header.schemaVersion);
		// inputHash(40..72) / payloadHash(72..104) はゼロのまま。
		PutU32(head.data() + 104, sectionCount);
		PutU32(head.data() + 108, 0u);

		auto writeEntry = [&](int index, AssetSectionTag tag, uint64_t offset, uint64_t size)
		{
			std::byte* e{ head.data() + EnvelopeSize + index * SectionEntrySize };
			PutU32(e + 0, static_cast<uint32_t>(tag));
			PutU16(e + 4, 0); // flags
			PutU16(e + 6, static_cast<uint16_t>(AssetCodec::None));
			PutU64(e + 8, offset);
			PutU64(e + 16, size);
			PutU64(e + 24, size); // rawSize(無圧縮)
		};

		int entry{ 0 };
		uint64_t cursor{ headerSize };
		if (importCount > 0) { writeEntry(entry++, AssetSectionTag::Imports, cursor, importBytes); cursor += importBytes; }
		if (softCount > 0) { writeEntry(entry++, AssetSectionTag::SoftRefs, cursor, softBytes); cursor += softBytes; }
		if (hasBulk) { writeEntry(entry++, AssetSectionTag::BulkIndex, cursor, bulkIndexBytes); cursor += bulkIndexBytes; }
		writeEntry(entry++, AssetSectionTag::Payload, cursor, static_cast<uint64_t>(payload.size()));

		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}
		if (!file->Write(zen::Span<const std::byte>{ head.data(), head.size() }))
		{
			return false;
		}

		// セクション本体。
		if (importCount > 0 && !file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(header.imports.data()), importBytes }))
		{
			return false;
		}
		if (softCount > 0 && !file->Write(zen::Span<const std::byte>{ reinterpret_cast<const std::byte*>(header.softReferences.data()), softBytes }))
		{
			return false;
		}
		if (hasBulk)
		{
			std::vector<std::byte> chunkBytes(static_cast<size_t>(bulkIndexBytes), std::byte{ 0 });
			for (size_t i = 0; i < bulkCount; ++i)
			{
				std::byte* d{ chunkBytes.data() + i * DiskChunkSize };
				const BulkChunkRef& c{ header.bulkChunks[i] };
				PutU32(d + 0, static_cast<uint32_t>(c.kind));
				PutU32(d + 4, static_cast<uint32_t>(c.codec));
				PutU64(d + 8, c.rawSize);
				if (c.kind == BulkChunkKind::ContentHash)
				{
					std::memcpy(d + 16, c.hash, 32);
				}
				else
				{
					PutU64(d + 16, c.offset);
					PutU64(d + 24, c.size);
				}
			}
			if (!file->Write(zen::Span<const std::byte>{ chunkBytes.data(), chunkBytes.size() }))
			{
				return false;
			}
		}

		if (!payload.empty() && !file->Write(payload))
		{
			return false;
		}
		for (size_t i = 0; i < bulkCount; ++i)
		{
			if (!bulk[i].empty() && !file->Write(bulk[i]))
			{
				return false;
			}
		}
		return true;
	}

	std::optional<AssetFileHeader> ReadAssetFileHeader(const char8_t* path)
	{
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return std::nullopt;
		}
		const int64_t fileSize{ file->Size() };
		if (fileSize < EnvelopeSize)
		{
			return std::nullopt;
		}

		std::byte envelope[EnvelopeSize]{};
		if (!ReadAt(*file, envelope, EnvelopeSize, 0))
		{
			return std::nullopt;
		}
		if (GetU32(envelope + 0) != Magic || GetU32(envelope + 4) != FormatVersion)
		{
			return std::nullopt;
		}
		const uint32_t headerSize{ GetU32(envelope + 12) };
		const uint32_t sectionCount{ GetU32(envelope + 104) };
		if (headerSize != static_cast<uint32_t>(EnvelopeSize + static_cast<int>(sectionCount) * SectionEntrySize)
			|| fileSize < static_cast<int64_t>(headerSize))
		{
			return std::nullopt;
		}

		AssetFileHeader header{};
		std::memcpy(&header.assetGuid, envelope + 16, GuidSize);
		header.assetTypeId = GetU32(envelope + 32);
		header.schemaVersion = GetU32(envelope + 36);

		std::vector<std::byte> dir(static_cast<size_t>(sectionCount) * SectionEntrySize, std::byte{ 0 });
		if (sectionCount > 0 && !ReadAt(*file, dir.data(), dir.size(), EnvelopeSize))
		{
			return std::nullopt;
		}

		for (uint32_t i = 0; i < sectionCount; ++i)
		{
			const std::byte* e{ dir.data() + i * SectionEntrySize };
			const auto tag{ static_cast<AssetSectionTag>(GetU32(e + 0)) };
			const uint64_t offset{ GetU64(e + 8) };
			const uint64_t size{ GetU64(e + 16) };
			if (offset < headerSize || offset > static_cast<uint64_t>(fileSize) || size > static_cast<uint64_t>(fileSize) - offset)
			{
				return std::nullopt;
			}

			if (tag == AssetSectionTag::Payload)
			{
				header.payloadOffset = offset;
				header.payloadLength = size;
			}
			else if (tag == AssetSectionTag::Imports || tag == AssetSectionTag::SoftRefs)
			{
				if (size % GuidSize != 0) { return std::nullopt; }
				std::vector<Guid>& out{ tag == AssetSectionTag::Imports ? header.imports : header.softReferences };
				out.resize(static_cast<size_t>(size) / GuidSize);
				if (size > 0 && !ReadAt(*file, reinterpret_cast<std::byte*>(out.data()), static_cast<size_t>(size), static_cast<int64_t>(offset)))
				{
					return std::nullopt;
				}
			}
			else if (tag == AssetSectionTag::BulkIndex)
			{
				if (size % DiskChunkSize != 0) { return std::nullopt; }
				std::vector<std::byte> body(static_cast<size_t>(size), std::byte{ 0 });
				if (size > 0 && !ReadAt(*file, body.data(), body.size(), static_cast<int64_t>(offset)))
				{
					return std::nullopt;
				}
				const size_t count{ static_cast<size_t>(size) / DiskChunkSize };
				header.bulkChunks.resize(count);
				for (size_t c = 0; c < count; ++c)
				{
					const std::byte* d{ body.data() + c * DiskChunkSize };
					BulkChunkRef& ref{ header.bulkChunks[c] };
					ref.kind = static_cast<BulkChunkKind>(GetU32(d + 0));
					ref.codec = static_cast<AssetCodec>(static_cast<uint16_t>(GetU32(d + 4)));
					ref.rawSize = GetU64(d + 8);
					if (ref.kind == BulkChunkKind::ContentHash)
					{
						std::memcpy(ref.hash, d + 16, 32);
					}
					else
					{
						ref.offset = GetU64(d + 16);
						ref.size = GetU64(d + 24);
					}
				}
			}
			// Debug/Thumbnail/未知タグはスキップ。
		}
		return header;
	}

	bool ReadAssetPayload(const char8_t* path, const AssetFileHeader& header, std::vector<std::byte>& outPayload)
	{
		outPayload.clear();
		if (header.payloadLength == 0)
		{
			return true;
		}
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return false;
		}
		outPayload.resize(static_cast<size_t>(header.payloadLength));
		return ReadAt(*file, outPayload.data(), outPayload.size(), static_cast<int64_t>(header.payloadOffset));
	}

	bool ReadAssetBulkChunk(const char8_t* path, const BulkChunkRef& chunk, std::vector<std::byte>& outBytes)
	{
		outBytes.clear();
		if (chunk.kind != BulkChunkKind::InlineOffset)
		{
			return false;
		}
		if (chunk.size == 0)
		{
			return true;
		}
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return false;
		}
		outBytes.resize(static_cast<size_t>(chunk.size));
		return ReadAt(*file, outBytes.data(), outBytes.size(), static_cast<int64_t>(chunk.offset));
	}

	std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader)
	{
		std::optional<AssetFileHeader> header{ ReadAssetFileHeader(path) };
		if (!header)
		{
			return std::nullopt;
		}
		std::vector<std::byte> payload{};
		if (!ReadAssetPayload(path, *header, payload))
		{
			return std::nullopt;
		}
		outHeader = *header;
		return BinaryReader{ std::move(payload), 0, header->schemaVersion };
	}
}
