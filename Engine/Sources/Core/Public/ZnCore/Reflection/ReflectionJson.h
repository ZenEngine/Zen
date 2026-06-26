#pragma once

#include <ZnCore/CoreApi.h>
#include <ZnCore/Strings/String.h>

/**
* TypeRegistry の全リフレクション情報を JSON 文字列へ直列化する(ファイル I/O は含まない)。
*
* C#エディタ・スクリプトバインディング・スキーマ系ツールの入力で、
* 「コンパイラが検証したランタイムメタデータを下流ジェネレータの真実にする」方針の出口。
* オフセット/サイズは offsetof 由来なので ABI 正確。デフォルト値は型をデフォルト構築した
* インスタンス(CDO 相当)から採取する。
*
* 出力先(ファイル)への書き出しは呼び出し側(FileSystem を持つ層)の責務。
* 例: Zen-Entry.exe --export-reflection は Saved/Reflection.json へ書く。
*/
namespace zen
{
	[[nodiscard]] ZNCORE_API String SerializeReflectionToJson();
}
