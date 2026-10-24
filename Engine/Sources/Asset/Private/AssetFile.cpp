#include <ZnAsset/AssetFile.h>
#include <ZnCore/Duration.h>
#include <ZnCore/Hal/PlatformProcess.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnFileSystem/IFileProvider.h>
#include <xxhash.h>
#include <cstdio>
#include <cstring>
#include <string>
#include <unordered_map>
#if defined(_WIN32)
#include <process.h> // _getpid
#include <share.h>   // _SH_DENYNO
#else
#include <unistd.h>  // getpid
#endif
#include <filesystem>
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

	namespace
	{
		bool SaveAssetFileImpl(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload,
			Span<const Span<const std::byte>> bulk, bool presetChunkRefs);

		/** CAS blob のパス(アセットと同ディレクトリの cas/<ハッシュ先頭 16B の hex>.bin。C# AssetCas.ResolvePath と同一)。 */
		[[nodiscard]] std::u8string ResolveCasPath(const char8_t* assetPath, const BulkChunkRef& chunk)
		{
			std::u8string casPath{ assetPath };
			const size_t slash{ casPath.find_last_of(u8"/\\") };
			casPath.resize(slash == std::u8string::npos ? 0 : slash + 1);
			casPath += u8"cas/";
			static constexpr char8_t kHex[]{ u8"0123456789ABCDEF" };
			for (int32_t i = 0; i < 16; ++i)
			{
				const uint8_t b{ static_cast<uint8_t>(chunk.hash[i]) };
				casPath += kHex[b >> 4];
				casPath += kHex[b & 0xF];
			}
			casPath += u8".bin";
			return casPath;
		}
	}

	bool SaveAssetFile(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload, Span<const Span<const std::byte>> bulk)
	{
		return SaveAssetFileImpl(path, header, payload, bulk, /*presetChunkRefs*/ false);
	}

	bool SaveAssetFileWithChunkRefs(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload)
	{
		for (const BulkChunkRef& chunk : header.bulkChunks)
		{
			if (chunk.kind != BulkChunkKind::ContentHash)
			{
				return false;
			}
		}
		return SaveAssetFileImpl(path, header, payload, {}, /*presetChunkRefs*/ true);
	}

	bool StoreAssetCasChunk(const char8_t* assetPath, const Span<const std::byte> bytes, BulkChunkRef& outChunk)
	{
		// ハッシュ = XXH3 128bit の正準形(ビッグエンディアン 16B)= C# System.IO.Hashing.XxHash128 と同じバイト列。
		const XXH128_hash_t hash{ XXH3_128bits(bytes.data(), bytes.size()) };
		XXH128_canonical_t canonical{};
		XXH128_canonicalFromHash(&canonical, hash);
		outChunk = BulkChunkRef{};
		outChunk.kind = BulkChunkKind::ContentHash;
		outChunk.codec = AssetCodec::None;
		outChunk.rawSize = static_cast<uint64_t>(bytes.size());
		std::memcpy(outChunk.hash, canonical.digest, 16);
		if (bytes.empty())
		{
			return true; // 空チャンクは blob を持たない(読み手も rawSize 0 を空として扱う)
		}

		IFileProvider& files{ IFileProvider::GetPhysicalProvider() };
		const std::u8string finalPath{ ResolveCasPath(assetPath, outChunk) };
		const std::u8string directory{ finalPath.substr(0, finalPath.find_last_of(u8'/')) };
		if (!files.MakeDirectory(directory.c_str()))
		{
			return false;
		}
		const auto existingMatches = [&]() -> bool
			{
				const std::unique_ptr<IFileHandle> existing{ files.OpenRead(finalPath.c_str()) };
				return existing && existing->Size() == static_cast<int64_t>(bytes.size());
			};
		if (existingMatches())
		{
			// 同じ内容 = 同じ名前(内容アドレス)。既存は書き換えず、再利用したことを更新時刻で示す
			// (CAS の GC は猶予時間より新しい blob を回収しない = product の公開前に消されない)。
			std::error_code touchError{};
			std::filesystem::last_write_time(std::filesystem::path{ finalPath }, std::filesystem::file_time_type::clock::now(), touchError);
			return true;
		}

		// 一時ファイル → 改名(原子的公開)。一時名は衝突しないよう Guid。
		const String tempSuffix{ Guid::Generate().ToString() };
		std::u8string tempPath{ finalPath };
		tempPath += u8".";
		tempPath += tempSuffix.c_str();
		tempPath += u8".tmp";
		{
			std::unique_ptr<IFileHandle> temp{ files.OpenWrite(tempPath.c_str()) };
			if (!temp || !temp->Write(bytes) || !temp->Flush())
			{
				temp.reset();
				std::error_code error{};
				std::filesystem::remove(std::filesystem::path{ tempPath }, error);
				return false;
			}
		}
		// 並行して同じ内容を公開する書き手がいる(同じ内容 = 同じ名前。単色テクスチャの小さな mip など、別のアセット同士でも起きる)。
		// 相手が置き換えている最中は、付け替えも既存の確認(開く)も一瞬失敗しうる(削除待ちの状態が見える)。
		// 内容アドレスなので「同じ大きさの既存がある」= 成功。短い間隔で数回やり直してから諦める
		// (並列 cook で Profile のツールが偶発的に「書込失敗」していた。EditorPerfMeasurement.md §9)。
		bool published{ false };
		for (uint32_t attempt{ 0 }; attempt < 8 && !published; ++attempt)
		{
			if (attempt > 0)
			{
				PlatformProcess::Sleep(Duration{ 0, 1'000'000u * attempt }); // 1, 2, ... 7 ms
			}
			published = files.RenameFile(tempPath.c_str(), finalPath.c_str()) || existingMatches();
		}
		std::error_code error{};
		std::filesystem::remove(std::filesystem::path{ tempPath }, error); // 付け替えた後なら既に無い(無害)
		return published;
	}

	namespace
	{
		/** CAS ディレクトリごとのピン記録(このプロセスの 1 本)。 */
		struct PinJournal final
		{
			std::u8string path{};
			std::FILE* file{ nullptr };
			std::unordered_map<std::u8string, uint32_t> counts{}; // blob 名(HEX32)→ ピン数
		};

		struct PinState final
		{
			std::mutex mutex{};
			std::unordered_map<std::u8string, PinJournal> journals{}; // CAS ディレクトリ → 記録

			~PinState()
			{
				for (auto& [directory, journal] : journals)
				{
					if (journal.file != nullptr)
					{
						std::fclose(journal.file); // 終了時は残骸になる(GC が消す)
					}
				}
			}
		};

		[[nodiscard]] uint64_t CurrentProcessId() noexcept
		{
#if defined(_WIN32)
			return static_cast<uint64_t>(_getpid());
#else
			return static_cast<uint64_t>(getpid());
#endif
		}

		PinState& GetPinState()
		{
			static PinState state{};
			return state;
		}

		/** blob パス → (CAS ディレクトリ, blob 名 HEX32)。形が違えば空。 */
		[[nodiscard]] std::pair<std::u8string, std::u8string> SplitBlobPath(const std::u8string_view blobPath)
		{
			const size_t slash{ blobPath.find_last_of(u8"/\\") };
			if (slash == std::u8string_view::npos)
			{
				return {};
			}
			std::u8string name{ blobPath.substr(slash + 1) };
			if (name.size() < 4 || name.substr(name.size() - 4) != u8".bin")
			{
				return {};
			}
			name.resize(name.size() - 4);
			return { std::u8string{ blobPath.substr(0, slash) }, std::move(name) };
		}

		/** 記録を開く(無ければ作る)。共有 = 読み書き可・削除不可(GC の生存判定)。 */
		PinJournal& OpenJournal(PinState& state, const std::u8string& directory)
		{
			PinJournal& journal{ state.journals[directory] };
			if (journal.file == nullptr)
			{
				const std::u8string pinDirectory{ directory + u8"/.pins" };
				(void)IFileProvider::GetPhysicalProvider().MakeDirectory(pinDirectory.c_str());
				journal.path = pinDirectory + u8"/" + std::u8string{ reinterpret_cast<const char8_t*>(std::to_string(CurrentProcessId()).c_str()) }
					+ u8"-" + std::u8string{ Guid::Generate().ToString().c_str() } + u8".pin";
#if defined(_WIN32)
				journal.file = _wfsopen(std::filesystem::path{ journal.path }.wstring().c_str(), L"ab", _SH_DENYNO);
#else
				journal.file = std::fopen(reinterpret_cast<const char*>(journal.path.c_str()), "ab");
#endif
			}
			return journal;
		}

		void AppendJournal(PinJournal& journal, const char sign, const std::u8string& name)
		{
			if (journal.file == nullptr)
			{
				return;
			}
			std::fputc(sign, journal.file);
			std::fwrite(name.data(), 1, name.size(), journal.file);
			std::fputc('\n', journal.file);
			std::fflush(journal.file); // GC が読むのは別プロセス = 即座にディスクへ
		}
	}

	void CasPins::Pin(const std::u8string_view blobPath)
	{
		const auto [directory, name]{ SplitBlobPath(blobPath) };
		if (name.empty())
		{
			return;
		}
		PinState& state{ GetPinState() };
		const std::scoped_lock lock{ state.mutex };
		PinJournal& journal{ OpenJournal(state, directory) };
		if (journal.counts[name]++ == 0)
		{
			AppendJournal(journal, '+', name);
		}
	}

	void CasPins::Unpin(const std::u8string_view blobPath)
	{
		const auto [directory, name]{ SplitBlobPath(blobPath) };
		if (name.empty())
		{
			return;
		}
		PinState& state{ GetPinState() };
		const std::scoped_lock lock{ state.mutex };
		const auto journal{ state.journals.find(directory) };
		if (journal == state.journals.end())
		{
			return;
		}
		const auto count{ journal->second.counts.find(name) };
		if (count == journal->second.counts.end())
		{
			return;
		}
		if (--count->second == 0)
		{
			journal->second.counts.erase(count);
			AppendJournal(journal->second, '-', name);
			if (journal->second.counts.empty())
			{
				// このディレクトリのピンが無くなった = 記録で守るものが無い。閉じて消す(次のピンで新しい記録を開く)。
				// 開いたままだと、一時的な CAS ディレクトリ(テスト・ツール)ごとにハンドルと消せない残骸が溜まる。
				if (journal->second.file != nullptr)
				{
					std::fclose(journal->second.file);
				}
				std::error_code error{};
				std::filesystem::remove(std::filesystem::path{ journal->second.path }, error);
				state.journals.erase(journal);
			}
		}
	}

	uint32_t CasPins::PinCount(const std::u8string_view blobPath)
	{
		const auto [directory, name]{ SplitBlobPath(blobPath) };
		PinState& state{ GetPinState() };
		const std::scoped_lock lock{ state.mutex };
		const auto journal{ state.journals.find(directory) };
		if (journal == state.journals.end())
		{
			return 0;
		}
		const auto count{ journal->second.counts.find(name) };
		return count != journal->second.counts.end() ? count->second : 0u;
	}

	std::u8string CasPins::JournalPath(const std::u8string_view blobPath)
	{
		const auto [directory, name]{ SplitBlobPath(blobPath) };
		PinState& state{ GetPinState() };
		const std::scoped_lock lock{ state.mutex };
		const auto journal{ state.journals.find(directory) };
		return journal != state.journals.end() ? journal->second.path : std::u8string{};
	}

	std::shared_ptr<AssetChunkSource> AssetChunkSource::OpenCas(const char8_t* assetPath, const BulkChunkRef& chunk)
	{
		if (chunk.kind != BulkChunkKind::ContentHash || chunk.rawSize == 0)
		{
			return nullptr;
		}
		std::u8string casPath{ ResolveCasPath(assetPath, chunk) };
		{
			// 在ることと大きさだけ確かめて閉じる(ハンドルは持ち続けない)。
			const std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(casPath.c_str()) };
			if (!file || file->Size() != static_cast<int64_t>(chunk.rawSize))
			{
				return nullptr;
			}
		}
		return std::make_shared<AssetChunkSource>(std::move(casPath), chunk);
	}

	AssetChunkSource::AssetChunkSource(std::u8string blobPath, const BulkChunkRef& chunk)
		: _blobPath{ std::move(blobPath) }
		, _chunk{ chunk }
	{
		CasPins::Pin(_blobPath);
	}

	AssetChunkSource::~AssetChunkSource()
	{
		CasPins::Unpin(_blobPath);
	}

	bool AssetChunkSource::Read(std::vector<std::byte>& outBytes) const
	{
		const std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(_blobPath.c_str()) };
		if (!file || file->Size() != static_cast<int64_t>(_chunk.rawSize))
		{
			return false; // GC 以外で消された / 壊れた = 明示的な読み込み失敗
		}
		outBytes.resize(static_cast<size_t>(_chunk.rawSize));
		return ReadAt(*file, outBytes.data(), outBytes.size(), 0);
	}

	bool AssetChunkSource::ReadRange(const uint64_t offset, const uint64_t size, std::vector<std::byte>& outBytes) const
	{
		outBytes.clear();
		if (size == 0 || offset > _chunk.rawSize || size > _chunk.rawSize - offset)
		{
			return false;
		}
		const std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenRead(_blobPath.c_str()) };
		if (!file || file->Size() != static_cast<int64_t>(_chunk.rawSize))
		{
			return false; // GC 以外で消された / 壊れた = 明示的な読み込み失敗
		}
		outBytes.resize(static_cast<size_t>(size));
		return ReadAt(*file, outBytes.data(), outBytes.size(), static_cast<int64_t>(offset));
	}

	namespace
	{
	/** ハッシュ対象のセクション(SectionDir の順)。 */
	struct HashedSection
	{
		AssetSectionTag tag{};
		Span<const std::byte> body{};
	};

	/**
	* ソース内容ハッシュ v1 を封筒へ入れる(C# ZenEditor.Core/Assets/SourceContentHash.cs と同じ定義・同じバイト列。
	* Docs/Design/AssetSystemV2.md §6)。正準列 = Thumbnail 以外の各セクションの tag(u32)+長さ(u64)+本体
	* (BulkIndex の InlineOffset 行は offset を 0 に)→ inline bulk を BulkIndex の順に 長さ(u64)+本体。
	* 置き場 = payloadHash[0..16) に XXH3-128 の正準形・[16] に種別 1、reserved(108)に有効の印 "ZSH1"。
	* 封筒の値(guid・型・版)は入れない(鍵を作る側が封筒から直接読む)。このランタイム writer は Thumbnail を書かない。
	*/
	[[nodiscard]] bool StampSourceContentHash(std::byte* head, const Span<const HashedSection> sections,
		const Span<const Span<const std::byte>> inlineBulk)
	{
		constexpr uint32_t SourceHashMarker{ 0x3148535Au }; // "ZSH1"(little-endian)
		constexpr uint8_t SourceHashKindV1{ 1 };
		const std::unique_ptr<XXH3_state_t, XXH_errorcode (*)(XXH3_state_t*)> state{ XXH3_createState(), &XXH3_freeState };
		if (!state || XXH3_128bits_reset(state.get()) != XXH_OK)
		{
			return false;
		}
		std::byte prefix[12]{};
		std::byte row[DiskChunkSize]{};
		for (const HashedSection& section : sections)
		{
			PutU32(prefix, static_cast<uint32_t>(section.tag));
			PutU64(prefix + 4, static_cast<uint64_t>(section.body.size()));
			XXH3_128bits_update(state.get(), prefix, sizeof(prefix));
			if (section.tag != AssetSectionTag::BulkIndex)
			{
				XXH3_128bits_update(state.get(), section.body.data(), section.body.size());
				continue;
			}
			for (size_t at = 0; at + DiskChunkSize <= section.body.size(); at += DiskChunkSize)
			{
				std::memcpy(row, section.body.data() + at, DiskChunkSize);
				if (GetU32(row) == static_cast<uint32_t>(BulkChunkKind::InlineOffset))
				{
					PutU64(row + 16, 0); // offset はサムネイルの大きさでずれるので入れない
				}
				XXH3_128bits_update(state.get(), row, DiskChunkSize);
			}
		}
		for (const Span<const std::byte>& chunk : inlineBulk)
		{
			PutU64(prefix, static_cast<uint64_t>(chunk.size()));
			XXH3_128bits_update(state.get(), prefix, 8);
			XXH3_128bits_update(state.get(), chunk.data(), chunk.size());
		}
		XXH128_canonical_t canonical{};
		XXH128_canonicalFromHash(&canonical, XXH3_128bits_digest(state.get()));
		std::memset(head + 72, 0, 32);
		std::memcpy(head + 72, canonical.digest, 16);
		head[72 + 16] = std::byte{ SourceHashKindV1 };
		PutU32(head + 108, SourceHashMarker);
		return true;
	}

	bool SaveAssetFileImpl(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload,
		Span<const Span<const std::byte>> bulk, const bool presetChunkRefs)
	{
		if (!header.assetGuid.IsValid())
		{
			return false;
		}

		const size_t importCount{ header.imports.size() };
		const size_t exportCount{ header.exports.size() };
		const size_t versionCount{ header.customVersions.size() };
		const size_t metaBytes{ header.registryMeta.size() };
		const size_t bulkCount{ presetChunkRefs ? header.bulkChunks.size() : bulk.size() };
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

		uint64_t bulkCursor{ payloadOffset + payload.size() };
		if (!presetChunkRefs)
		{
			header.bulkChunks.clear();
			header.bulkChunks.resize(bulkCount);
		}
		for (size_t i = 0; i < bulk.size(); ++i)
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
		// inputHash(40..72) はゼロ。payloadHash(72..104)と reserved(108)はソース内容ハッシュ(下の StampSourceContentHash)。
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

		// セクション本体を先に組む(ソース内容ハッシュを封筒へ入れてから書くため)。
		// 行は明示シリアライズ(構造体の pad をディスクへ漏らさない=決定性)。
		std::vector<std::byte> importRows(static_cast<size_t>(importBytes), std::byte{ 0 });
		for (size_t i = 0; i < importCount; ++i)
		{
			std::byte* d{ importRows.data() + i * ImportRowSize };
			const AssetImportRow& row{ header.imports[i] };
			std::memcpy(d, &row.guid, GuidSize);
			PutU32(d + 16, row.expectedTypeId.value);
			d[20] = static_cast<std::byte>(row.kind);
			d[21] = static_cast<std::byte>(row.usage);
		}
		std::vector<std::byte> exportRows(static_cast<size_t>(exportBytes), std::byte{ 0 });
		for (size_t i = 0; i < exportCount; ++i)
		{
			std::byte* d{ exportRows.data() + i * ExportRowSize };
			const AssetExportRow& row{ header.exports[i] };
			PutU32(d + 0, row.subId);
			PutU32(d + 4, row.typeId.value);
			PutU32(d + 8, row.outerSubId);
			PutU32(d + 12, row.flags);
			PutU64(d + 16, row.dataOffset);
			PutU64(d + 24, row.dataSize);
		}
		std::vector<std::byte> versionRows(static_cast<size_t>(versionBytes), std::byte{ 0 });
		for (size_t i = 0; i < versionCount; ++i)
		{
			std::byte* d{ versionRows.data() + i * CustomVersionRowSize };
			PutU32(d + 0, header.customVersions[i].systemId);
			PutU32(d + 4, header.customVersions[i].version);
		}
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

		// SectionDir と同じ順(ImportMap → ExportMap → RegistryMeta → CustomVersions → BulkIndex → Payload)。
		HashedSection sections[6]{};
		size_t hashedCount{ 0 };
		if (importCount > 0) { sections[hashedCount++] = { AssetSectionTag::ImportMap, { importRows.data(), importRows.size() } }; }
		if (exportCount > 0) { sections[hashedCount++] = { AssetSectionTag::ExportMap, { exportRows.data(), exportRows.size() } }; }
		if (metaBytes > 0) { sections[hashedCount++] = { AssetSectionTag::RegistryMeta, { header.registryMeta.data(), metaBytes } }; }
		if (versionCount > 0) { sections[hashedCount++] = { AssetSectionTag::CustomVersions, { versionRows.data(), versionRows.size() } }; }
		if (hasBulk) { sections[hashedCount++] = { AssetSectionTag::BulkIndex, { chunkBytes.data(), chunkBytes.size() } }; }
		sections[hashedCount++] = { AssetSectionTag::Payload, payload };
		if (!StampSourceContentHash(head.data(), Span<const HashedSection>{ sections, hashedCount }, bulk))
		{
			return false;
		}

		std::unique_ptr<IFileHandle> file{ IFileProvider::GetPhysicalProvider().OpenWrite(path) };
		if (!file)
		{
			return false;
		}
		if (!file->Write(zen::Span<const std::byte>{ head.data(), head.size() }))
		{
			return false;
		}
		for (size_t i = 0; i + 1 < hashedCount; ++i) // Payload(最後)は下で書く
		{
			if (!sections[i].body.empty() && !file->Write(sections[i].body))
			{
				return false;
			}
		}

		if (!payload.empty() && !file->Write(payload))
		{
			return false;
		}
		for (size_t i = 0; i < bulk.size(); ++i)
		{
			if (!bulk[i].empty() && !file->Write(bulk[i]))
			{
				return false;
			}
		}
		return true;
	}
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
					row.usage = static_cast<AssetRefUsage>(d[21]);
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
			const std::u8string casPath{ ResolveCasPath(path, chunk) };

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
