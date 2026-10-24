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
	class ObjectRefTranslator; // ZnCore/Reflection/ObjectRefTranslator.h

	/**
	* TypeInfoに従ってオブジェクトをタグ付きで書き出す。
	* `refs` = オブジェクト参照(EntityRef / ComponentRef)のハンドル → id 変換器。nullptr なら id 0(無効)で書く
	* (生のハンドル値は書かない)。
	*/
	ZNFILESYSTEM_API void SaveTagged(BinaryWriter& writer, const void* object, const TypeInfo& type,
		ObjectRefTranslator* refs = nullptr);

	/**
	* タグ付きデータをオブジェクトへ読み込む。
	* 未知フィールドはスキップ、欠落フィールドは現在の値のまま。
	* データ破損(サイズ不整合)の場合のみfalseを返す。
	* `refs` = オブジェクト参照の id → ハンドル変換器。nullptr なら参照フィールドには**触らない**(現在の値のまま)。
	*/
	[[nodiscard]] ZNFILESYSTEM_API bool LoadTagged(BinaryReader& reader, void* object, const TypeInfo& type,
		ObjectRefTranslator* refs = nullptr);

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
