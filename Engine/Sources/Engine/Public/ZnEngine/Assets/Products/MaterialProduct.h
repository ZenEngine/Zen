#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h>
#include <cstdint>

namespace zen
{
	/**
	* マテリアル product の wire 宣言(AssetSystemV2 §5。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(schema.json から生成される MaterialProductWriter)、読み手は ResMaterial
	* (ProductBlobView::Open + 固定オフセット直読み)。レイアウト変更 = ProductVersion が変わり
	* 旧 cooked は Open 失敗 → 再 cook(migration は存在しない)。
	*
	* 実体データ(パラメータブロック / PS DXIL)は blob に埋めず bulk チャンク参照(u32 の BulkIndex 行番号)。
	*/
	ZNSTRUCT(Product)
	struct MaterialProductTexture final
	{
		/** パラメータブロック内のバイトオフセット(bindless SRV index を焼き込む u32 欄の位置)。 */
		ZNPROPERTY(Field = 1)
		uint32_t offsetInBlock{ 0 };

		/** 参照テクスチャの identity(ブリッジ層が SRV へ解決する)。 */
		ZNPROPERTY(Field = 2)
		Guid texture{};
	};

	// CsWriter: 書き手は C#(MaterialCooker → 生成 MaterialProductWriter)。span 要素
	// (MaterialProductTexture)は root の参照から自動同梱される。
	ZNSTRUCT(Product, CsWriter)
	struct MaterialProduct final
	{
		/** 生成ソースのハッシュ(PSO 共有キー。同一グラフ構造 = 同一ハッシュ = PSO 共有)。 */
		ZNPROPERTY(Field = 1)
		ProductStringRef sourceHash{};

		/** パラメータブロック(GeneratedMaterialParams と同レイアウト・既定値焼き込み済み)の bulk チャンク。 */
		ZNPROPERTY(Field = 2)
		uint32_t paramBlockChunk{ 0 };

		/** 生成 PS DXIL(G-Buffer 直描き)の bulk チャンク。 */
		ZNPROPERTY(Field = 3)
		uint32_t pixelShaderChunk{ 0 };

		/** VisBuffer マテリアルリゾルブ用 PS DXIL の bulk チャンク。 */
		ZNPROPERTY(Field = 4)
		uint32_t resolveShaderChunk{ 0 };

		/** パラメータブロック内のテクスチャ参照表。 */
		ZNPROPERTY(Field = 5)
		ProductSpan<MaterialProductTexture> textures{};
	};
}
