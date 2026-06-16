#pragma once
#include <ZnAsset/AssetApi.h>
#include <ZnFileSystem/Archive.h>
#include <ZnCore/Misc/Guid.h>
#include <optional>
#include <vector>

/**
* アセットファイル形式 (v1)。
*
* 1ファイルをヘッダ部とpayload部に分ける:
*
*   [ヘッダ]   magic 'ZNAS' / headerVersion / headerSize / assetGuid(16B)
*              / assetTypeId / payloadVersion / 依存Guid表
*   [payload]  シリアライズ済みバイト列(タグ付き or ネイティブ)。headerSizeの位置から開始
*
* 設計意図:
* - Guidはファイル本体に埋め込む(サイドカー.meta方式にしない)。コミット漏れ・孤児メタが
*   構造的に起きない。代償としてファイルコピー=Guid複製が必ず起きるため、アセットレジストリは
*   「同一Guidが複数パスにあれば新しい方を再発行」を必須ルールとする。
* - ヘッダだけを読む高速パス(ReadAssetFileHeader)を提供する。レジストリのスキャンや
*   依存グラフ構築はpayloadのパースなしで行える(これがヘッダ/payload分割の目的)。
* - dependenciesは「このアセットが参照する他アセットのGuid」(インポート表)。
*   AssetRef<T>導入後はSave時にシリアライザが自動収集する。
* - headerSizeを持つため、ヘッダは後方互換を保って拡張できる(古いリーダーは知らない分を飛ばす)。
*/
namespace zen
{
	struct AssetFileHeader final
	{
		/** このアセットの一次identity。 */
		Guid assetGuid{};

		/** payloadのルート型(TypeInfoのTypeId)。型違いのロードを弾くために使う。 */
		uint32_t assetTypeId{ 0 };

		/** payloadのスキーマバージョン(BinaryReader::GetVersion()で見えるもの)。 */
		uint32_t payloadVersion{ 0 };

		/** このアセットが参照する他アセットのGuid(インポート表)。 */
		std::vector<Guid> dependencies{};
	};

	/** ヘッダ+payload(writerの内容)をアセットファイルとして保存する。 */
	[[nodiscard]] ZNASSET_API bool SaveAssetFile(const char8_t* path, const AssetFileHeader& header, const BinaryWriter& payload);

	/**
	* ヘッダだけを読む(payloadは読まない)。
	* アセットレジストリのスキャン・依存グラフ構築用の高速パス。
	*/
	[[nodiscard]] ZNASSET_API std::optional<AssetFileHeader> ReadAssetFileHeader(const char8_t* path);

	/**
	* アセットファイル全体を読み、payload先頭に位置づけたリーダーを返す。
	* リーダーのGetVersion()はpayloadVersionを返す。
	*/
	[[nodiscard]] ZNASSET_API std::optional<BinaryReader> LoadAssetFile(const char8_t* path, AssetFileHeader& outHeader);
}
