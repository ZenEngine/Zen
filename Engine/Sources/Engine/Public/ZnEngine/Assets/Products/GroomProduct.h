#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/** 頂点 LOD の段数(0 = 最も細かい)。 */
	inline constexpr uint32_t kGroomProductVertexLodCount{ 3 };
	/** 1 グルームの上限(LOD0)。cook がこれを超える入力をエラーにし、ロードも拒否する。 */
	inline constexpr uint32_t kGroomProductMaxPoints{ 4'000'000 };
	inline constexpr uint32_t kGroomProductMaxStrands{ 200'000 };
	/** ガイド番号の「無し」。 */
	inline constexpr uint16_t kGroomProductNoGuide{ 0xFFFF };

	/**
	* 量子化した点(8B。Docs/Design/StrandHair.md §2.2)。位置はクラスタの境界箱の中の 16bit、
	* 半径はグルームの最大半径に対する 8bit、u は根 0 → 先 255。
	*/
	ZNSTRUCT(Product)
	struct GroomProductPoint final
	{
		ZNPROPERTY() uint16_t x{ 0 };
		ZNPROPERTY() uint16_t y{ 0 };
		ZNPROPERTY() uint16_t z{ 0 };
		ZNPROPERTY() uint8_t radius{ 0 };
		ZNPROPERTY() uint8_t u{ 0 };
	};

	/**
	* ストランド 1 本(40B)。点は頂点 LOD ごとの点バッファの連続した範囲(根 → 先)。
	* product は配列を持てないので、LOD とガイドの欄は番号付きの欄に分ける。
	*/
	ZNSTRUCT(Product)
	struct GroomProductStrand final
	{
		ZNPROPERTY() uint32_t pointOffset0{ 0 };
		ZNPROPERTY() uint32_t pointOffset1{ 0 };
		ZNPROPERTY() uint32_t pointOffset2{ 0 };
		/** 根から先までの長さ(m)。 */
		ZNPROPERTY() float length{ 0.0f };
		/** 頭皮の UV(0..65535)。 */
		ZNPROPERTY() uint16_t rootU{ 0 };
		ZNPROPERTY() uint16_t rootV{ 0 };
		ZNPROPERTY() uint16_t cluster{ 0 };
		/** ストランドごとの乱数(シェーダの揺らぎ・間引きの判定)。 */
		ZNPROPERTY() uint16_t seed{ 0 };
		/** 従うガイド(GroomProduct::guides の番号。無し = kGroomProductNoGuide)と重み(和 = 255)。 */
		ZNPROPERTY() uint16_t guide0{ kGroomProductNoGuide };
		ZNPROPERTY() uint16_t guide1{ kGroomProductNoGuide };
		ZNPROPERTY() uint16_t guide2{ kGroomProductNoGuide };
		ZNPROPERTY() uint8_t guideWeight0{ 0 };
		ZNPROPERTY() uint8_t guideWeight1{ 0 };
		ZNPROPERTY() uint8_t guideWeight2{ 0 };
		/** 各 LOD の点数(2 以上。段が粗いほど少ない)。 */
		ZNPROPERTY() uint8_t pointCount0{ 0 };
		ZNPROPERTY() uint8_t pointCount1{ 0 };
		ZNPROPERTY() uint8_t pointCount2{ 0 };
		/** グループ(髪 / 眉 / まつ毛 …)= マテリアルスロット。 */
		ZNPROPERTY() uint8_t group{ 0 };
		ZNPROPERTY() uint8_t reserved0{ 0 };
		ZNPROPERTY() uint8_t reserved1{ 0 };
		ZNPROPERTY() uint8_t reserved2{ 0 };
	};

	/** クラスタ(カリング・LOD・シミュレーションの単位)。ストランドは [firstStrand, firstStrand + strandCount) に並ぶ。 */
	ZNSTRUCT(Product)
	struct GroomProductCluster final
	{
		/** 全点(LOD0)の境界箱(m)。点の量子化の基準。 */
		ZNPROPERTY() float boundsMinX{ 0.0f };
		ZNPROPERTY() float boundsMinY{ 0.0f };
		ZNPROPERTY() float boundsMinZ{ 0.0f };
		ZNPROPERTY() float boundsMaxX{ 0.0f };
		ZNPROPERTY() float boundsMaxY{ 0.0f };
		ZNPROPERTY() float boundsMaxZ{ 0.0f };
		/** 根の重心。 */
		ZNPROPERTY() float rootCenterX{ 0.0f };
		ZNPROPERTY() float rootCenterY{ 0.0f };
		ZNPROPERTY() float rootCenterZ{ 0.0f };
		/** クラスタ内の最長のストランド(m)。 */
		ZNPROPERTY() float maxLength{ 0.0f };
		ZNPROPERTY() uint32_t firstStrand{ 0 };
		ZNPROPERTY() uint32_t strandCount{ 0 };
	};

	/**
	* ストランドの髪の product(アセット型 "Zen.Groom"。Docs/Design/StrandHair.md §2.2)。
	* 書き手は GroomCook(BuildGroomProductBlob)。読み手は ResGroom。
	*
	* - strands はクラスタ順。クラスタの中は決定的な乱数順(「先頭 k% を描く」が一様な間引きになる)。
	* - 今は全データを blob の中に持つ(点は最大 400 万 × 8B × 3 段)。ページ単位のストリーミングが要るようになったら bulk へ出す。
	*/
	ZNSTRUCT(Product)
	struct GroomProduct final
	{
		ZNPROPERTY() ProductSpan<GroomProductPoint> points0{};
		ZNPROPERTY() ProductSpan<GroomProductPoint> points1{};
		ZNPROPERTY() ProductSpan<GroomProductPoint> points2{};
		ZNPROPERTY() ProductSpan<GroomProductStrand> strands{};
		ZNPROPERTY() ProductSpan<GroomProductCluster> clusters{};
		/** ガイドのストランド番号(strands の添字)。 */
		ZNPROPERTY() ProductSpan<uint32_t> guides{};
		/** 半径の量子化の基準(m)。 */
		ZNPROPERTY() float maxRadius{ 0.0f };
		/** グルーム全体の境界箱(m)。 */
		ZNPROPERTY() float boundsMinX{ 0.0f };
		ZNPROPERTY() float boundsMinY{ 0.0f };
		ZNPROPERTY() float boundsMinZ{ 0.0f };
		ZNPROPERTY() float boundsMaxX{ 0.0f };
		ZNPROPERTY() float boundsMaxY{ 0.0f };
		ZNPROPERTY() float boundsMaxZ{ 0.0f };
	};
}
