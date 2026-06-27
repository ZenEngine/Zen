#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnFileSystem/Archive.h>
#include <ZnCore/Containers/Span.h>
#include <ZnCore/Misc/Guid.h>
#include <cstddef>
#include <cstdint>
#include <optional>
#include <vector>

/**
* アセットファイル形式 (ZNAS v1)。
*
* レイアウトは C# 側 `ZenEditor.Core/Assets/AssetFile.cs` と**完全一致**(little-endian・固定幅・暗黙パディングなし):
*
*   [エンベロープ 112B] magic 'ZNAS' / formatVersion / flags / headerSize
*                       / assetGuid(16B=Low,High) / assetTypeId / schemaVersion
*                       / inputHash(32B) / payloadHash(32B) / sectionCount / reserved
*   [セクションディレクトリ] sectionCount × 32B { tag / flags / codec / offset / size / rawSize }
*   [セクション本体] 順序: Imports → SoftRefs → BulkIndex → Debug → Thumbnail → Payload(常に最後)
*       Imports/SoftRefs : Guid(16B) × n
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
		Imports = 1,
		SoftRefs = 2,
		BulkIndex = 3,
		Debug = 4,
		Payload = 5,
		Thumbnail = 6,
	};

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
		uint32_t assetTypeId{ 0 };

		/** payload のスキーマバージョン。 */
		uint32_t schemaVersion{ 0 };

		std::vector<Guid> imports{};
		std::vector<Guid> softReferences{};
		std::vector<BulkChunkRef> bulkChunks{};

		// 読み込み時のみ設定: Payload セクションのファイル内位置(本体は遅延読み)。
		uint64_t payloadOffset{ 0 };
		uint64_t payloadLength{ 0 };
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

	/** bulk チャンク本体を読む(InlineOffset のみ対応)。 */
	[[nodiscard]] ZNASSET_API bool ReadAssetBulkChunk(
		const char8_t* path, const BulkChunkRef& chunk, std::vector<std::byte>& outBytes);

	/**
	* ヘッダを読み、payload をリーダーとして返す簡易版(タグ付き payload の読み出し用)。
	* GetVersion() は schemaVersion を返す。bulk は別途 ReadAssetBulkChunk で読む。
	*/
	[[nodiscard]] ZNASSET_API std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader);
}
