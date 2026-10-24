#pragma once

#include <ZnUiCore/Geometry/UiGeometry.h>
#include <cstdint>

namespace zen::ui
{
	/**
	* UiViewportSlot ウィジェットが paint 時に発行する「シーン viewport をこの矩形へ合成せよ」項目。
	* **矩形の真実は UI layout**(arrange 結果)にあり、コンポジタ/入力配送はこれを受け取るだけ。
	*
	* - viewportId は不透明な 64bit(Engine の ViewportId の raw。UiCore は Engine を知らない)
	* - rect は UiRoot のレイアウト空間(**論理px**)。backbuffer 物理px への変換(contentScale 乗算)は
	*   消費側=合成ルートの責務(UiCore は DPI を知らない)
	* - **リスト順 = 合成順**(paint 走査順がそのまま重なり順=先頭が下)。手動の順序フィールドは持たない
	*/
	struct UiViewportSlotItem final
	{
		uint64_t viewportId{ 0 };
		UiRect rect{};
	};
}
