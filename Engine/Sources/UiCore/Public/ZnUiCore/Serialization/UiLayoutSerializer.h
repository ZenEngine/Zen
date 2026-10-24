#pragma once

#include <ZnCore/Containers/Span.h>
#include <ZnCore/Strings/String.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstddef>
#include <memory>
#include <vector>

namespace zen::ui
{
	class UiWidget;

	/**
	* ウィジェットツリー ⇔ マークアップ。**2形式**を持つ(xaml / baml と同じ二層):
	*
	*  - **JSON(ソース)**: 人/エディタが書くオーサリング形式。差分が読め、ホットリロードできる。
	*    名前駆動(StructuredArchive)。**ランタイムでは読まない**(dev/エディタ経路のみ)
	*  - **バイナリ(cooked)**: `.znasset` の payload に入る形式。ID駆動のタグ付き
	*    (TaggedSerialization = {fieldId, kind, size})なので**パース不要・前方互換・高速**。
	*    シッピングビルドはこちらしか読まない
	*
	* cooker が JSON → バイナリへ落とす(プロパティの意味論は TypeInfo ただ1つで、両形式で同一)。
	*
	* ノードは `{ "type": "<型名>", "properties": { <ZNPROPERTY 群> }, "children": [ ... ] }`。
	* - type は **リフレクションの型名**(UiWidgetFactory の登録名と同一)
	* - properties は TypeInfo 駆動(WriteReflected/ReadReflected)。型に ZNPROPERTY を足すだけで増える
	* - children は AcceptsChildren な型のみ。読み込みは AddChildFromData(DSL と同じ経路)
	*
	* 読み込み後は各ウィジェットの OnPropertiesChanged が呼ばれる(setter を通らないため、
	* 派生キャッシュ=整形結果・状態色などをここで作り直す契約)。
	*
	* 注意: **エディタでの編集はサブツリーの再構築**であり、diff/reconcile は行わない
	* (フレームワークの規約どおり。アニメ状態は編集で飛ぶ)。
	*/
	namespace UiLayoutSerializer
	{
		/** ツリーを JSON テキストへ(失敗時は空文字列。outError に理由)。 */
		[[nodiscard]] ZNUICORE_API String SaveToJson(
			const UiWidget& root, bool prettyPrint = true, String* outError = nullptr);

		/** JSON テキストからツリーを構築(失敗時は nullptr。outError に理由)。 */
		[[nodiscard]] ZNUICORE_API std::unique_ptr<UiWidget> LoadFromJson(StringView json, String* outError = nullptr);

		//--- cooked(バイナリ)。ランタイムはこちらだけを読む。

		/** ツリーを cooked バイナリへ(cooker が使う。ノード=型名+タグ付きプロパティ+子)。 */
		[[nodiscard]] ZNUICORE_API std::vector<std::byte> SaveToBinary(const UiWidget& root);

		/** cooked バイナリからツリーを構築(パース無し=ID駆動でフィールドへ直接流す)。 */
		[[nodiscard]] ZNUICORE_API std::unique_ptr<UiWidget> LoadFromBinary(
			Span<const std::byte> data, String* outError = nullptr);
	}
}
