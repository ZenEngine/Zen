#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* レベル product の wire 宣言(Docs/Design/GameFramework.md §3。この POD 宣言 = レイアウトの単一真実)。
	* Prefab と同じエンティティ列に、レベル全体の設定を足したもの。読み手は ResLevel だけ(Prefab は PrefabProduct のまま)。
	* 書き手は C#(LevelCooker → 生成 LevelProductWriter)。設定が参照する資産は cook が Hard の依存(Imports)にする。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct LevelProduct final
	{
		/** cooked エンティティ列(PrefabProduct::entities と同じ形式。復号は PrefabInstantiator)。 */
		ZNPROPERTY(Field = 1)
		ProductSpan<uint8_t> entities{};
		/** レベル設定: 既定の Experience(ScriptData 資産)。defaultExperienceChoice が Use のときだけ意味を持つ。 */
		ZNPROPERTY(Field = 2)
		Guid defaultExperience{};
		/** レベル設定: Experience の指定(ExperienceChoice の数値。0 = 継承 / 1 = 指定 / 2 = 構成なし)。 */
		ZNPROPERTY(Field = 3)
		uint8_t defaultExperienceChoice{ 0 };
		/**
		* World Partition の目録('ZNWP'。Docs/Design/WorldPartition.md §14.2)。空 = 分割しないレベル(entities が全部)。
		* 分割したレベルでは entities = 常時常駐の個体だけで、残りはセルごとの塊としてここに入る。読み手は WorldPartitionSubsystem。
		*/
		ZNPROPERTY(Field = 4)
		ProductSpan<uint8_t> partition{};
	};
}
