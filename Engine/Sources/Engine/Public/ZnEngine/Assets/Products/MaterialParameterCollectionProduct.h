#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* Material Parameter Collection のパラメータ 1 本(Docs/Design/MaterialParameterCollection.md)。
	* 値は GPU の float4 レジスタ列に置かれ、スカラもベクトルも **1 パラメータ = 1 レジスタ**(スカラは x 成分)。
	* 同一性は parameterId(リネーム不変)、name はマテリアルノード/スクリプト API の引き口。
	*/
	ZNSTRUCT(Product)
	struct MaterialParameterCollectionEntry final
	{
		ZNPROPERTY(Field = 1)
		Guid parameterId{};
		ZNPROPERTY(Field = 2)
		ProductStringRef name{};
		/** コレクション内のレジスタ index(float4 単位)。 */
		ZNPROPERTY(Field = 3)
		uint32_t registerIndex{ 0 };
		/** 成分数(1 = スカラ / 4 = ベクトル)。 */
		ZNPROPERTY(Field = 4)
		uint32_t componentCount{ 1 };
	};

	/**
	* Material Parameter Collection product(アセット型 "Zen.MaterialParameterCollection")。
	* 書き手は C#(MaterialParameterCollectionCooker → 生成 Writer)。読み手は ResMaterialParameterCollection。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct MaterialParameterCollectionProduct final
	{
		/** パラメータ表(レジスタ index 昇順)。 */
		ZNPROPERTY(Field = 1)
		ProductSpan<MaterialParameterCollectionEntry> parameters{};
		/** 既定値(float × 4 × レジスタ数。レジスタ数 = defaults.count / 4)。 */
		ZNPROPERTY(Field = 2)
		ProductSpan<float> defaults{};
	};
}
