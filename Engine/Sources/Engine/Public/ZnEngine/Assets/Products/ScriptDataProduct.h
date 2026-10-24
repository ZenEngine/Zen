#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* ScriptData product の wire 宣言(Docs/Design/ScriptData.md §4。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(ScriptDataCooker → 生成 ScriptDataProductWriter)、読み手は ResScriptData。
	* C++ は中身を解釈しない: 型名(C# の完全名)と値(ZTFS v2)を運ぶだけで、インスタンス化は C# 側(ScriptDataLoader)。
	* 値が参照するアセットは cook が Hard の依存(Imports)にするので、ResourceManager が一緒に読み込む。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct ScriptDataProduct final
	{
		/** クラスの正典名(C# の完全名。旧名は C# 側の型の解決表が読み替える)。 */
		ZNPROPERTY(Field = 1)
		ProductStringRef typeName{};
		/** [ZnProperty] フィールドの値(ZTFS v2 document)。 */
		ZNPROPERTY(Field = 2)
		ProductSpan<uint8_t> values{};
	};
}
