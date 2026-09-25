#pragma once

#include <ZnCore/Strings/String.h>
#include <ZnUiCore/UiCoreApi.h>

#include <cstdint>

namespace zen::ui
{
	/**
	* 登録済みウィジェットの「作法」をエディタへ渡す(UI レイアウトエディタのパレット・配置判定・Slot 欄)。
	*
	* 各型を 1 個生成して本人に答えさせる —— 子の数(GetMaxDataChildren)・子の配置パラメータ
	* (GetChildSlotFields)は振る舞いそのもの(virtual)なので、表を別に持たない。パレットの
	* "カテゴリ/表示名" は生成レジストリの登録(ZEN_UI_REGISTER_WIDGET_PALETTE)から取る。
	*
	* 形式(version 1):
	* `{ "version": 1, "widgets": [ { "type", "palette"?, "maxChildren"(-1=無制限), "template"?, "slotFields": [名前...] } ] }`
	* template = パレットから置いたときの 1 ノードのマークアップ(ApplyDesignerDefaults を適用済み。文字列)。
	* slotFields の名前は UiLayoutParams のリフレクション名(kUiSlotFieldNames)。
	*/
	namespace UiWidgetCatalog
	{
		inline constexpr int64_t kVersion{ 1 };

		/** 全登録型の作法を JSON で返す(登録順)。 */
		[[nodiscard]] ZNUICORE_API String DescribeToJson();
	}
}
