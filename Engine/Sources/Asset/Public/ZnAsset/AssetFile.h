#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnAsset/ProductBlob.h> // ProductStorage(payload の所有バイト列)
#include <ZnFileSystem/Archive.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Misc/AssetTypeId.h>
#include <cstddef>
#include <cstdint>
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
	struct AssetImportRow final
	{
		Guid guid{};
		AssetTypeId expectedTypeId{};
		AssetRefKind kind{ AssetRefKind::Hard };
		uint8_t pad[3]{};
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

	/** bulk チャンク本体を読む(InlineOffset のみ対応)。 */
	[[nodiscard]] ZNASSET_API bool ReadAssetBulkChunk(
		const char8_t* path, const BulkChunkRef& chunk, std::vector<std::byte>& outBytes);

	/**
	* ヘッダを読み、payload をリーダーとして返す簡易版(タグ付き payload の読み出し用)。
	* GetVersion() は schemaVersion を返す。bulk は別途 ReadAssetBulkChunk で読む。
	*/
	[[nodiscard]] ZNASSET_API std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader);
}
