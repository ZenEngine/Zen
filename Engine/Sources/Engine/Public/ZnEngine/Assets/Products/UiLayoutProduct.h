#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* UI レイアウト product の wire 宣言(この POD 宣言 = レイアウトの単一真実)。
	* 中身は cooked マークアップのタグ付きバイナリ(UiLayoutSerializer が復号)をそのまま span で包む。
	* ZPRB で包む意味は **ロード時の version 照合(fail-loud)** — PrefabProduct と同じ理由。
	* CsWriter: 書き手は C#(UiLayoutCooker → 生成 UiLayoutProductWriter)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct UiLayoutProduct final
	{
		/** cooked マークアップ(タグ付きバイナリ。復号は Ui 統合層=UiLayoutSerializer)。 */
		ZNPROPERTY(Field = 1)
		ProductSpan<uint8_t> markup{};
	};
}
