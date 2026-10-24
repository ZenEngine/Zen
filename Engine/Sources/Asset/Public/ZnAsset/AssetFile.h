#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnAsset/ProductBlob.h> // ProductStorage(payload の所有バイト列)
#include <ZnFileSystem/Archive.h>
#include <ZnFileSystem/FileHandle.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Misc/AssetTypeId.h>
#include <ZnCore/Misc/EnumBitFlags.h>
#include <cstddef>
#include <cstdint>
#include <memory>
#include <mutex>
#include <optional>
#include <string>
#include <string_view>
#include <vector>

/**
* アセットファイル形式 (ZNAS v2。AssetSystemV2 §4)。
*
* レイアウトは C# 側 `ZenEditor.Core/Assets/AssetFile.cs` と**完全一致**(little-endian・固定幅・暗黙パディングなし):
*
*   [エンベロープ 112B] magic 'ZNAS' / formatVersion=2 / flags(HasBulk/Product) / headerSize
*                       / assetGuid(16B=Low,High) / assetTypeId / schemaVersion(product では ProductVersion)
*                       / inputHash(32B) / payloadHash(32B) / sectionCount / reserved
*   [セクションディレクトリ] sectionCount × 32B { tag / flags / codec / offset / size / rawSize }
*   [セクション本体] 順序: ImportMap → ExportMap → RegistryMeta → CustomVersions
*                        → BulkIndex → BulkNames → Debug → Thumbnail → Payload(常に最後)
*       ImportMap        : AssetImportRow(24B) × n … v1 の Imports/SoftRefs を RefKind 付き単一表に統合
*       ExportMap        : AssetExportRow(32B) × n … パッケージ内オブジェクト表(単一型は 1 行 subId=0)
*       RegistryMeta     : FieldId タグ付き blob(名前等。payload を開かないブラウズ用)
*       CustomVersions   : { systemId u32, version u32 } × n
*       BulkIndex        : DiskChunkRef(48B) × n
*       Debug            : UTF-8 バイト列(エディタ用メタ)
*       Payload          : 不透明バイト列(タグ付き等)。headerSize 以降・末尾側
*       [bulk0][bulk1]…  : BulkIndex の InlineOffset が指す bulk 本体(Payload 直後に連結)
*
* 設計意図(C# 版と同じ): Guid をファイル本体へ埋め込む / ヘッダだけ読む高速パス /
* 重い bulk(頂点・インデックス等)は Payload と分離し遅延ロードできる。
*/
namespace zen
{
	/** セクション種別(C# AssetSectionTag と一致)。 */
	enum class AssetSectionTag : uint32_t
	{
		// 1 = v1 Imports / 2 = v1 SoftRefs(廃止・tombstone。番号は再利用しない)
		BulkIndex = 3,
		Debug = 4,
		Payload = 5,
		Thumbnail = 6,
		ImportMap = 7,
		ExportMap = 8,
		RegistryMeta = 9,
		CustomVersions = 10,
		// BulkIndex 行の宣言パス名表([count u32]+count×[len u16][UTF-8])。C# 編集側のスロット束縛用。
		// C# は宣言パスの ordinal 順で bulk を並べる(位置は宣言順ではない)ので、source アセットを読む
		// native cooker は AssetFileHeader::bulkNames で名前解決する(2026-09-15)。product の行番号直参照は不変。
		BulkNames = 11,
	};

	/** 参照の種別(C# AssetRefKind と一致)。 */
	enum class AssetRefKind : uint8_t
	{
		Hard = 0,      // ロード時に閉包へ含める
		Soft = 1,      // identity のみ保持(自動ロードしない)
		Streaming = 2, // residency manager 経由(予約)
		EditorOnly = 3, // cook で strip される
	};

	/** ImportMap の 1 行(24B)。 */
	/**
	* 参照の使われ方(ImportMap 行の byte 21。ビットの組)。依存解決(fan-out)の時点でランタイムへ宣言される
	* (ResourceManager::GetDeclaredUsage)。0 = 宣言なし(従来の行と同じ)。C# AssetRefUsage と同値。
	*/
	enum class AssetRefUsage : uint8_t
	{
		None = 0,
		/** 参照先テクスチャの全 mip を GPU で読む(クランプを通らない)= ロード時点で全 mip の常駐要求を出す。 */
		FullMipResidency = 1 << 0,
	};
	ZEN_IMPLEMENT_FLAG_OPERATORS(AssetRefUsage)

	struct AssetImportRow final
	{
		Guid guid{};
		AssetTypeId expectedTypeId{};
		AssetRefKind kind{ AssetRefKind::Hard };
		AssetRefUsage usage{ AssetRefUsage::None };
		uint8_t pad[2]{};
	};
	static_assert(sizeof(AssetImportRow) == 24);

	/** ExportMap の 1 行(32B)。dataOffset/Size は Payload セクション内相対。 */
	struct AssetExportRow final
	{
		uint32_t subId{ 0 };
		AssetTypeId typeId{};
		uint32_t outerSubId{ 0 };
		uint32_t flags{ 0 };
		uint64_t dataOffset{ 0 };
		uint64_t dataSize{ 0 };
	};
	static_assert(sizeof(AssetExportRow) == 32);

	/** CustomVersions の 1 行(8B)。 */
	struct AssetCustomVersionRow final
	{
		uint32_t systemId{ 0 };
		uint32_t version{ 0 };
	};
	static_assert(sizeof(AssetCustomVersionRow) == 8);

	/** bulk チャンクの圧縮コーデック(C# AssetCodec と一致)。 */
	enum class AssetCodec : uint16_t
	{
		None = 0,
		LZ4 = 1,
		Oodle = 2,
		Zstd = 3,
	};

	/** bulk チャンク参照の種別(C# BulkChunkKind と一致)。 */
	enum class BulkChunkKind : uint32_t
	{
		InlineOffset = 0,
		ContentHash = 1,
	};

	/** bulk/派生チャンクへの参照。InlineOffset=ファイル内 offset、ContentHash=CAS。 */
	struct BulkChunkRef final
	{
		BulkChunkKind kind{ BulkChunkKind::InlineOffset };
		AssetCodec codec{ AssetCodec::None };
		uint64_t rawSize{ 0 };

		// kind == InlineOffset
		uint64_t offset{ 0 };
		uint64_t size{ 0 };

		// kind == ContentHash(32B)
		std::byte hash[32]{};
	};

	struct AssetFileHeader final
	{
		/** このアセットの一次 identity(C# AssetId=Low,High と同一 16B)。 */
		Guid assetGuid{};

		/** payload のルート型(TypeInfo の TypeId)。 */
		AssetTypeId assetTypeId{};

		/** payload のスキーマバージョン(product パッケージでは ProductVersion)。 */
		uint32_t schemaVersion{ 0 };

		/** cooked product コンテナなら true(flags の Product ビット)。 */
		bool isProduct{ false };

		std::vector<AssetImportRow> imports{};
		std::vector<AssetExportRow> exports{};
		std::vector<AssetCustomVersionRow> customVersions{};
		std::vector<std::byte> registryMeta{};
		std::vector<BulkChunkRef> bulkChunks{};
		/** bulkChunks と同数・同順の宣言パス(BulkNames セクション。無ければ空)。 */
		std::vector<std::u8string> bulkNames{};

		/** 宣言パス → bulk 行番号(無ければ SIZE_MAX)。 */
		[[nodiscard]] size_t FindBulkChunk(std::u8string_view name) const noexcept
		{
			for (size_t i = 0; i < bulkNames.size(); ++i)
			{
				if (bulkNames[i] == name) return i;
			}
			return static_cast<size_t>(-1);
		}

		// 読み込み時のみ設定: Payload セクションのファイル内位置(本体は遅延読み)。
		uint64_t payloadOffset{ 0 };
		uint64_t payloadLength{ 0 };

		/** ロード fan-out に使う Hard 参照の Guid 列(ImportMap から抽出)。 */
		[[nodiscard]] std::vector<Guid> HardImportGuids() const
		{
			std::vector<Guid> result{};
			result.reserve(imports.size());
			for (const AssetImportRow& row : imports)
			{
				if (row.kind == AssetRefKind::Hard)
				{
					result.push_back(row.guid);
				}
			}
			return result;
		}
	};

	/**
	* エンベロープ+ディレクトリ+各セクション+payload(+bulk)を書き出す。
	* bulk を渡すと BulkIndex セクションを作り、各 bulk 本体を payload 直後へ連結、offset を焼く。
	* header.bulkChunks は本関数が確定させる(呼び出し側の指定は無視)。
	*/
	[[nodiscard]] ZNASSET_API bool SaveAssetFile(
		const char8_t* path,
		AssetFileHeader& header,
		Span<const std::byte> payload,
		Span<const Span<const std::byte>> bulk = {});

	/** ヘッダ(+ bulk index)だけを読む高速パス。payload/bulk 本体は読まない。 */
	[[nodiscard]] ZNASSET_API std::optional<AssetFileHeader> ReadAssetFileHeader(const char8_t* path);

	/** Payload セクション本体を読む(ヘッダの payloadOffset/Length を使う)。 */
	[[nodiscard]] ZNASSET_API bool ReadAssetPayload(
		const char8_t* path, const AssetFileHeader& header, std::vector<std::byte>& outPayload);

	/**
	* Payload セクション本体を **product blob の所有バイト列**として読む(整列保証つき)。
	* 読み手はこれを保持したまま `ProductView<T>::Open` でき、コピーを挟まない(AssetSystemV2 §5)。
	*/
	[[nodiscard]] ZNASSET_API bool ReadAssetPayload(
		const char8_t* path, const AssetFileHeader& header, ProductStorage& outPayload);

	/** bulk チャンク本体を読む(InlineOffset = ファイル内 / ContentHash = アセットと同ディレクトリの cas/)。 */
	[[nodiscard]] ZNASSET_API bool ReadAssetBulkChunk(
		const char8_t* path, const BulkChunkRef& chunk, std::vector<std::byte>& outBytes);

	/**
	* バイト列を CAS(アセット assetPath と同じディレクトリの cas/<xxHash128>.bin。C# AssetCas と同一規約)へ置き、
	* ContentHash のチャンク参照を返す。write-if-absent(同じ内容 = 同じ名前は書かない)+ 一時ファイル→改名の原子的公開。
	* 内容アドレス = 一度公開した blob の中身は変わらない(再 cook は新しい内容を新しい名前へ書く)。
	*/
	[[nodiscard]] ZNASSET_API bool StoreAssetCasChunk(const char8_t* assetPath, Span<const std::byte> bytes, BulkChunkRef& outChunk);

	/**
	* 事前に作ったチャンク参照(StoreAssetCasChunk の ContentHash)をそのまま BulkIndex に書いて保存する
	* (ファイル内 bulk なし)。header.bulkChunks は ContentHash だけであること。
	*/
	[[nodiscard]] ZNASSET_API bool SaveAssetFileWithChunkRefs(const char8_t* path, AssetFileHeader& header, Span<const std::byte> payload);

	/**
	* CAS blob のピン(このプロセスがまだ使う blob の宣言。GC はピンされた blob を回収しない)。
	* 記録 = CAS ディレクトリの `.pins/<pid>-<id>.pin`(プロセスごと・CAS ディレクトリごとに 1 本)へ `+<HEX32>\n` / `-<HEX32>\n` を
	* 追記するジャーナル(HEX32 = blob 名 = ハッシュ先頭 16B の大文字 16 進)。記録ファイルはそのディレクトリのピンがある間ずっと開いたまま
	* (読み取り・書き込み共有・**削除は拒む**)= GC は「消せない記録 = 生きたプロセス」を読み、「消せた記録 = 終了したプロセスの残骸」を捨てる。
	* そのディレクトリのピンが 0 になったら記録を閉じて消す(次のピンで新しい記録を開く)。
	* blob ごとにファイルハンドルを持ち続けない(持つのは記録 1 本だけ)。GC は ZenEditor.Core AssetCasGarbageCollector(同じ規約)。
	* スレッド安全。Windows 以外では削除拒否が効かない(GC の生存判定が使えない = GC は Windows でのみ回す)。
	*/
	class ZNASSET_API CasPins final
	{
	public:
		/** blob(`<dir>/cas/<HEX32>.bin` の絶対パス)をピンする(数える。0→1 で記録へ追記)。 */
		static void Pin(std::u8string_view blobPath);
		/** ピンを外す(1→0 で記録へ追記)。 */
		static void Unpin(std::u8string_view blobPath);
		/** このプロセスでのピン数(テスト・診断用)。 */
		[[nodiscard]] static uint32_t PinCount(std::u8string_view blobPath);
		/** blobPath の CAS ディレクトリに対するこのプロセスの記録ファイル(無ければ空。テスト・診断用)。 */
		[[nodiscard]] static std::u8string JournalPath(std::u8string_view blobPath);
	};

	/**
	* CAS チャンクの読み出し元(不変の blob を**ピンして**持つ。ファイルハンドルは持ち続けない)。
	*  - 生存中はその blob をピンする(CasPins)= GC が回収しない。所有は共有ポインタ(資産の世代と、非同期の読み込み要求が
	*    共に持つ = 世代が破棄されても読み込み要求が残る間はピンが残る)。
	*  - 読み出しのたびに blob を開いて閉じる(内容アドレス = 同じ名前は同じ内容。再 cook は別の名前へ書くので、この世代の内容を読む)。
	*  - スレッド安全。ファイル内(InlineOffset)のチャンクは対象外。
	*  - GC 以外の手段で blob を消された場合は守れない(読み出しが失敗する = 明示的な読み込み失敗になる)。
	*/
	class ZNASSET_API AssetChunkSource final
	{
	public:
		/** CAS のチャンクを開く(ContentHash でない・無い・大きさ違い = null)。資産ロード(ワーカースレッド)から呼ぶ。 */
		[[nodiscard]] static std::shared_ptr<AssetChunkSource> OpenCas(const char8_t* assetPath, const BulkChunkRef& chunk);

		AssetChunkSource(std::u8string blobPath, const BulkChunkRef& chunk);
		~AssetChunkSource();
		AssetChunkSource(const AssetChunkSource&) = delete;
		AssetChunkSource& operator=(const AssetChunkSource&) = delete;

		/** blob を読む(宣言サイズと一致しなければ失敗)。 */
		[[nodiscard]] bool Read(std::vector<std::byte>& outBytes) const;
		/** blob の一部範囲を読む(メッシュのページ = ページ本体の中の byte 範囲。宣言サイズ・範囲の外は失敗)。 */
		[[nodiscard]] bool ReadRange(uint64_t offset, uint64_t size, std::vector<std::byte>& outBytes) const;
		[[nodiscard]] const BulkChunkRef& Chunk() const noexcept { return _chunk; }
		[[nodiscard]] const std::u8string& BlobPath() const noexcept { return _blobPath; }

	private:
		std::u8string _blobPath{};
		BulkChunkRef _chunk{};
	};

	/**
	* ヘッダを読み、payload をリーダーとして返す簡易版(タグ付き payload の読み出し用)。
	* GetVersion() は schemaVersion を返す。bulk は別途 ReadAssetBulkChunk で読む。
	*/
	[[nodiscard]] ZNASSET_API std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader);
}
