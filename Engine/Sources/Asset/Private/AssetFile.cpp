#include <ZnAsset/AssetFile.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <cstring>
#include <memory>

// ZNAS v2。レイアウトは C# `ZenEditor.Core/Assets/AssetFile.cs` と完全一致(little-endian・固定幅)。
namespace zen
{
	namespace
	{
		constexpr uint32_t Magic{ 0x53414E5Au }; // "ZNAS"
		constexpr uint32_t FormatVersion{ 2 }; // v1 は読めない(全量 v2 移行済)
		constexpr int EnvelopeSize{ 112 };
		constexpr int SectionEntrySize{ 32 };
		constexpr int DiskChunkSize{ 48 };
		constexpr int GuidSize{ 16 };
		constexpr int ImportRowSize{ 24 };
		constexpr int ExportRowSize{ 32 };
		constexpr int CustomVersionRowSize{ 8 };
		constexpr uint32_t FlagHasBulk{ 1u << 0 };
		constexpr uint32_t FlagProduct{ 1u << 1 };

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
		const size_t exportCount{ header.exports.size() };
		const size_t versionCount{ header.customVersions.size() };
		const size_t metaBytes{ header.registryMeta.size() };
		const size_t bulkCount{ bulk.size() };
		const bool hasBulk{ bulkCount > 0 };

		// 出現するセクション(順序: ImportMap → ExportMap → RegistryMeta → CustomVersions → BulkIndex → Payload)。
		// Debug/Thumbnail はランタイム writer では出さない。
		uint32_t sectionCount{ 1 }; // Payload は常に存在
		if (importCount > 0) { ++sectionCount; }
		if (exportCount > 0) { ++sectionCount; }
		if (metaBytes > 0) { ++sectionCount; }
		if (versionCount > 0) { ++sectionCount; }
		if (hasBulk) { ++sectionCount; }

		const uint32_t headerSize{ static_cast<uint32_t>(EnvelopeSize + static_cast<int>(sectionCount) * SectionEntrySize) };

		// payload(props)直後から bulk を連結する。bulkChunks に offset を焼く。
		const uint64_t importBytes{ static_cast<uint64_t>(importCount) * ImportRowSize };
		const uint64_t exportBytes{ static_cast<uint64_t>(exportCount) * ExportRowSize };
		const uint64_t versionBytes{ static_cast<uint64_t>(versionCount) * CustomVersionRowSize };
		const uint64_t bulkIndexBytes{ static_cast<uint64_t>(bulkCount) * DiskChunkSize };
		const uint64_t payloadOffset{ headerSize + importBytes + exportBytes + metaBytes + versionBytes + bulkIndexBytes };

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
		const uint32_t flags{ (hasBulk ? FlagHasBulk : 0u) | (header.isProduct ? FlagProduct : 0u) };
		PutU32(head.data() + 0, Magic);
		PutU32(head.data() + 4, FormatVersion);
		PutU32(head.data() + 8, flags);
		PutU32(head.data() + 12, headerSize);
		std::memcpy(head.data() + 16, &header.assetGuid, GuidSize); // AssetId(Low,High) と同一 16B
		PutU32(head.data() + 32, header.assetTypeId.value);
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
		if (importCount > 0) { writeEntry(entry++, AssetSectionTag::ImportMap, cursor, importBytes); cursor += importBytes; }
		if (exportCount > 0) { writeEntry(entry++, AssetSectionTag::ExportMap, cursor, exportBytes); cursor += exportBytes; }
		if (metaBytes > 0) { writeEntry(entry++, AssetSectionTag::RegistryMeta, cursor, metaBytes); cursor += metaBytes; }
		if (versionCount > 0) { writeEntry(entry++, AssetSectionTag::CustomVersions, cursor, versionBytes); cursor += versionBytes; }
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

		// セクション本体。行は明示シリアライズ(構造体の pad をディスクへ漏らさない=決定性)。
		if (importCount > 0)
		{
			std::vector<std::byte> rows(static_cast<size_t>(importBytes), std::byte{ 0 });
			for (size_t i = 0; i < importCount; ++i)
			{
				std::byte* d{ rows.data() + i * ImportRowSize };
				const AssetImportRow& row{ header.imports[i] };
				std::memcpy(d, &row.guid, GuidSize);
				PutU32(d + 16, row.expectedTypeId.value);
				d[20] = static_cast<std::byte>(row.kind);
			}
			if (!file->Write(zen::Span<const std::byte>{ rows.data(), rows.size() })) { return false; }
		}
		if (exportCount > 0)
		{
			std::vector<std::byte> rows(static_cast<size_t>(exportBytes), std::byte{ 0 });
			for (size_t i = 0; i < exportCount; ++i)
			{
				std::byte* d{ rows.data() + i * ExportRowSize };
				const AssetExportRow& row{ header.exports[i] };
				PutU32(d + 0, row.subId);
				PutU32(d + 4, row.typeId.value);
				PutU32(d + 8, row.outerSubId);
				PutU32(d + 12, row.flags);
				PutU64(d + 16, row.dataOffset);
				PutU64(d + 24, row.dataSize);
			}
			if (!file->Write(zen::Span<const std::byte>{ rows.data(), rows.size() })) { return false; }
		}
		if (metaBytes > 0 && !file->Write(zen::Span<const std::byte>{ header.registryMeta.data(), metaBytes }))
		{
			return false;
		}
		if (versionCount > 0)
		{
			std::vector<std::byte> rows(static_cast<size_t>(versionBytes), std::byte{ 0 });
			for (size_t i = 0; i < versionCount; ++i)
			{
				std::byte* d{ rows.data() + i * CustomVersionRowSize };
				PutU32(d + 0, header.customVersions[i].systemId);
				PutU32(d + 4, header.customVersions[i].version);
			}
			if (!file->Write(zen::Span<const std::byte>{ rows.data(), rows.size() })) { return false; }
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
		header.isProduct = (GetU32(envelope + 8) & FlagProduct) != 0;
		std::memcpy(&header.assetGuid, envelope + 16, GuidSize);
		header.assetTypeId = AssetTypeId{ GetU32(envelope + 32) };
		header.schemaVersion = GetU32(envelope + 36);

		std::vector<std::byte> dir(static_cast<size_t>(sectionCount) * SectionEntrySize, std::byte{ 0 });
		if (sectionCount > 0 && !ReadAt(*file, dir.data(), dir.size(), EnvelopeSize))
		{
			return std::nullopt;
		}

		for (uint32_t i = 0; i < sectionCount; ++i)
		{
			const std::byte* e{ dir.data() + i * SectionEntrySize };
			const uint32_t tag{ GetU32(e + 0) };
			const uint64_t offset{ GetU64(e + 8) };
			const uint64_t size{ GetU64(e + 16) };
			if (offset < headerSize || offset > static_cast<uint64_t>(fileSize) || size > static_cast<uint64_t>(fileSize) - offset)
			{
				return std::nullopt;
			}

			auto readBody = [&](std::vector<std::byte>& out) -> bool
			{
				out.resize(static_cast<size_t>(size));
				return size == 0 || ReadAt(*file, out.data(), out.size(), static_cast<int64_t>(offset));
			};

			if (tag == static_cast<uint32_t>(AssetSectionTag::Payload))
			{
				header.payloadOffset = offset;
				header.payloadLength = size;
			}
			else if (tag == static_cast<uint32_t>(AssetSectionTag::ImportMap))
			{
				if (size % ImportRowSize != 0) { return std::nullopt; }
				std::vector<std::byte> body{};
				if (!readBody(body)) { return std::nullopt; }
				const size_t count{ static_cast<size_t>(size) / ImportRowSize };
				header.imports.resize(count);
				for (size_t r = 0; r < count; ++r)
				{
					const std::byte* d{ body.data() + r * ImportRowSize };
					AssetImportRow& row{ header.imports[r] };
					std::memcpy(&row.guid, d, GuidSize);
					row.expectedTypeId = AssetTypeId{ GetU32(d + 16) };
					row.kind = static_cast<AssetRefKind>(d[20]);
				}
			}
			else if (tag == static_cast<uint32_t>(AssetSectionTag::ExportMap))
			{
				if (size % ExportRowSize != 0) { return std::nullopt; }
				std::vector<std::byte> body{};
				if (!readBody(body)) { return std::nullopt; }
				const size_t count{ static_cast<size_t>(size) / ExportRowSize };
				header.exports.resize(count);
				for (size_t r = 0; r < count; ++r)
				{
					const std::byte* d{ body.data() + r * ExportRowSize };
					AssetExportRow& row{ header.exports[r] };
					row.subId = GetU32(d + 0);
					row.typeId = AssetTypeId{ GetU32(d + 4) };
					row.outerSubId = GetU32(d + 8);
					row.flags = GetU32(d + 12);
					row.dataOffset = GetU64(d + 16);
					row.dataSize = GetU64(d + 24);
				}
			}
			else if (tag == static_cast<uint32_t>(AssetSectionTag::RegistryMeta))
			{
				if (!readBody(header.registryMeta)) { return std::nullopt; }
			}
			else if (tag == static_cast<uint32_t>(AssetSectionTag::CustomVersions))
			{
				if (size % CustomVersionRowSize != 0) { return std::nullopt; }
				std::vector<std::byte> body{};
				if (!readBody(body)) { return std::nullopt; }
				const size_t count{ static_cast<size_t>(size) / CustomVersionRowSize };
				header.customVersions.resize(count);
				for (size_t r = 0; r < count; ++r)
				{
					const std::byte* d{ body.data() + r * CustomVersionRowSize };
					header.customVersions[r] = AssetCustomVersionRow{ GetU32(d + 0), GetU32(d + 4) };
				}
			}
			else if (tag == static_cast<uint32_t>(AssetSectionTag::BulkIndex))
			{
				if (size % DiskChunkSize != 0) { return std::nullopt; }
				std::vector<std::byte> body{};
				if (!readBody(body)) { return std::nullopt; }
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
			else if (tag == static_cast<uint32_t>(AssetSectionTag::BulkNames))
			{
				// [count u32] + count × [len u16][UTF-8](C# AssetFile.EncodeBulkNames と対)。壊れていれば空のまま。
				std::vector<std::byte> body{};
				if (!readBody(body)) { return std::nullopt; }
				header.bulkNames.clear();
				if (body.size() >= 4)
				{
					const size_t count{ GetU32(body.data()) };
					size_t cursor{ 4 };
					for (size_t n = 0; n < count; ++n)
					{
						if (cursor + 2 > body.size()) { header.bulkNames.clear(); break; }
						const size_t len{ static_cast<size_t>(static_cast<uint8_t>(body[cursor])) | (static_cast<size_t>(static_cast<uint8_t>(body[cursor + 1])) << 8) };
						cursor += 2;
						if (cursor + len > body.size()) { header.bulkNames.clear(); break; }
						header.bulkNames.emplace_back(reinterpret_cast<const char8_t*>(body.data() + cursor), len);
						cursor += len;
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

	bool ReadAssetPayload(const char8_t* path, const AssetFileHeader& header, ProductStorage& outPayload)
	{
		// 整列保証つきの所有バッファへ直接読む(vector 経由の中継コピーを挟まない)。
		outPayload.Reset();
		if (header.payloadLength == 0)
		{
			return true;
		}
		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(path) };
		if (!file)
		{
			return false;
		}
		ProductStorage storage{ ProductStorage::Allocate(static_cast<size_t>(header.payloadLength)) };
		if (!ReadAt(*file, storage.MutableBytes().data(), storage.Size(), static_cast<int64_t>(header.payloadOffset)))
		{
			return false;
		}
		outPayload = std::move(storage);
		return true;
	}

	bool ReadAssetBulkChunk(const char8_t* path, const BulkChunkRef& chunk, std::vector<std::byte>& outBytes)
	{
		outBytes.clear();
		if (chunk.kind == BulkChunkKind::ContentHash)
		{
			// CAS 参照: アセットと同ディレクトリの cas/<hash16 hex>.bin(C# AssetCas と同一規約。
			// ハッシュ欄 32B のうち先頭 16B = xxHash128、残りゼロ。ファイル名は先頭 16B の hex)。
			// アセットファイルからの相対解決なのでディレクトリごと移動しても成立する(relocatable)。
			if (chunk.rawSize == 0)
			{
				return true;
			}
			std::u8string casPath{ path };
			const size_t slash{ casPath.find_last_of(u8"/\\") };
			casPath.resize(slash == std::u8string::npos ? 0 : slash + 1);
			casPath += u8"cas/";
			static constexpr char8_t kHex[]{ u8"0123456789ABCDEF" };
			for (int i = 0; i < 16; ++i)
			{
				const uint8_t b{ static_cast<uint8_t>(chunk.hash[i]) };
				casPath += kHex[b >> 4];
				casPath += kHex[b & 0xF];
			}
			casPath += u8".bin";

			std::unique_ptr<IFileHandle> casFile{ IFileProvider::GetPhysicalProvider().OpenRead(casPath.c_str()) };
			if (!casFile)
			{
				return false; // ストア欠落 = fail-loud(ロード失敗 → 再 cook で復旧)
			}
			const int64_t casSize{ casFile->Size() };
			if (casSize < 0 || static_cast<uint64_t>(casSize) != chunk.rawSize)
			{
				return false; // 宣言サイズ不一致 = 破損扱い
			}
			outBytes.resize(static_cast<size_t>(chunk.rawSize));
			return ReadAt(*casFile, outBytes.data(), outBytes.size(), 0);
		}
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
