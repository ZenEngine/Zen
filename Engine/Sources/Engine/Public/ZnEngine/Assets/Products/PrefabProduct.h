#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* Prefab product の wire 宣言(この POD 宣言 = レイアウトの単一真実)。
	* 中身はタグ付きバイナリのエンティティ列('ZPFB' 内部フォーマット=PrefabInstantiator が復号)を
	* そのまま span で包むだけ。ZPRB で包む意味は **ロード時の version 照合(fail-loud)**:
	* 旧 cooked は ProductBlobView::Open 失敗 → 再 cook 対象(他の Res* と同じ保証。
	* 旧: 生バイト丸コピーで検証が実体化時まで遅延していた)。
	* CsWriter: 書き手は C#(PrefabCooker → 生成 PrefabProductWriter)。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct PrefabProduct final
	{
		/** cooked エンティティ列(タグ付きバイナリ。復号は PrefabInstantiator)。 */
		ZNPROPERTY(Field = 1)
		ProductSpan<uint8_t> entities{};
	};
}
