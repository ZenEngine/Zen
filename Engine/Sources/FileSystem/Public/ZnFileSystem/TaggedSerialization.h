#pragma once
#include "Archive.h"
#include <ZnFileSystem/FileSystemApi.h>
#include <ZnCore/Reflection/TypeInfo.h>

/**
* リフレクション駆動のタグ付きシリアライズ([3]層)。
*
* アセット・セーブデータなど「スキーマが進化するデータ」の本流。
* 各フィールドを {fieldId, kind, payloadSize, payload} のタグ付きで書き出すため:
* - フィールドの追加   → 旧ファイルには無い = デフォルト値のまま(LoadTaggedは触らない)
* - フィールドの削除   → 未知のfieldIdとしてスキップされる
* - フィールドの並べ替え → IDで照合するので影響なし
* - 型の変更           → kind不一致としてスキップされる(壊れない)
* 注意: fieldIdはフィールド名のハッシュなので、リネームは「削除+追加」として扱われる。
*
* 高速だが脆い生フォーマットが必要な場所(バルクデータ等)は、
* Archive.hの手書きSerialize([2]層)を使うこと。
*
* 使い方:
*   BinaryWriter writer{ 1 }; // 引数はバージョン
*   SaveTagged(writer, playerData);
*   SaveArchiveToFile(writer, u8"Saved/Player.bin");
*
*   if (std::optional<BinaryReader> reader{ LoadArchiveFromFile(u8"Saved/Player.bin") })
*   {
*       PlayerData playerData{}; // 欠落フィールドはこのデフォルト値が残る
*       bool ok = LoadTagged(*reader, playerData);
*   }
*/
namespace zen
{
	/** TypeInfoに従ってオブジェクトをタグ付きで書き出す。 */
	ZNFILESYSTEM_API void SaveTagged(BinaryWriter& writer, const void* object, const TypeInfo& type);

	/**
	* タグ付きデータをオブジェクトへ読み込む。
	* 未知フィールドはスキップ、欠落フィールドは現在の値のまま。
	* データ破損(サイズ不整合)の場合のみfalseを返す。
	*/
	[[nodiscard]] ZNFILESYSTEM_API bool LoadTagged(BinaryReader& reader, void* object, const TypeInfo& type);

	template<ReflectedStruct T>
	void SaveTagged(BinaryWriter& writer, const T& object)
	{
		SaveTagged(writer, &object, T::StaticTypeInfo());
	}

	template<ReflectedStruct T>
	[[nodiscard]] bool LoadTagged(BinaryReader& reader, T& object)
	{
		return LoadTagged(reader, &object, T::StaticTypeInfo());
	}
}
