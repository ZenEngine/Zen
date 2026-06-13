#pragma once

/**
* TypeRegistryの全リフレクション情報をJSONへ書き出す。
*
* C#エディタ・スクリプトバインディング・スキーマ系ツールの入力で、
* 「コンパイラが検証したランタイムメタデータを下流ジェネレータの真実にする」方針の出口。
* オフセット/サイズはoffsetof由来なのでABI正確。デフォルト値は型をデフォルト構築した
* インスタンス(CDO相当)から採取する。
*
* 実行: Zen-Entry.exe -ExportReflection (Saved/Reflection.json に出力して終了)
*/
namespace zen
{
	[[nodiscard]] bool ExportReflectionToJson(const char8_t* path);
}
