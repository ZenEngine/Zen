#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/** アルベドの掛け方(SubsurfaceProfileProduct::albedoMode)。 */
	inline constexpr uint8_t kSubsurfaceAlbedoModePost{ 0 };    // ぼかした放射照度にアルベドを掛ける(細部がぼけない)
	inline constexpr uint8_t kSubsurfaceAlbedoModePrePost{ 1 }; // ぼかしの前後に √アルベドを掛ける(細部が少し滲む)

	/**
	* サブサーフェスのプロファイル product(アセット型 "Zen.SubsurfaceProfile"。Docs/Design/SubsurfaceScattering.md §8.1 / §8.6)。
	* 書き手は C#(SubsurfaceProfileCooker → 生成 Writer)。読み手は ResSubsurfaceProfile。
	*
	* 値は**ランタイムがそのまま使う形**で持つ(距離はメートル)。編集側の指定方法(拡散距離を直接 / 平均自由行程と代表アルベド)の
	* 違いは cook が吸収し、ここには求めた拡散距離だけが載る。product は配列を持てないので色は成分ごとの欄に分ける。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct SubsurfaceProfileProduct final
	{
		/** Burley の拡散距離 d(m)。チャネルごと。最大のチャネルが半径サンプリングの基準になる。 */
		ZNPROPERTY(Field = 1)
		float diffusionDistanceR{ 0.003f };
		ZNPROPERTY(Field = 2)
		float diffusionDistanceG{ 0.00105f };
		ZNPROPERTY(Field = 3)
		float diffusionDistanceB{ 0.0006f };

		/** 背面光の透過の強さ(0 = 透過なし)。 */
		ZNPROPERTY(Field = 4)
		float transmission{ 1.0f };
		/** 厚みピン 1.0 に対応する実距離(m)。 */
		ZNPROPERTY(Field = 5)
		float thicknessScale{ 0.02f };
		/** シャドウマップの深度差 → 透過の厚みの倍率(0 = 幾何厚みを使わない)。 */
		ZNPROPERTY(Field = 6)
		float shadowThickness{ 1.0f };

		/** 二層鏡面: ローブ 0(鋭い方)の粗さ倍率 / ローブ 1(広い方)の粗さ倍率 / ローブ 1 の重み(0 = 単層)。 */
		ZNPROPERTY(Field = 7)
		float roughness0{ 0.75f };
		ZNPROPERTY(Field = 8)
		float roughness1{ 1.3f };
		ZNPROPERTY(Field = 9)
		float lobeMix{ 0.85f };

		/** 境界の色(棄却したサンプルの重みのうち中心値へ戻す割合。0 = 有効な重みだけで正規化 = v1 と同じ)。 */
		ZNPROPERTY(Field = 10)
		float boundaryBleedR{ 0.0f };
		ZNPROPERTY(Field = 11)
		float boundaryBleedG{ 0.0f };
		ZNPROPERTY(Field = 12)
		float boundaryBleedB{ 0.0f };

		/** 透過光の色の補正(透過率に掛ける)。 */
		ZNPROPERTY(Field = 13)
		float transmissionTintR{ 1.0f };
		ZNPROPERTY(Field = 14)
		float transmissionTintG{ 1.0f };
		ZNPROPERTY(Field = 15)
		float transmissionTintB{ 1.0f };

		/** 透過の前方散乱ローブの法線の歪み(v1 は定数 0.3)。 */
		ZNPROPERTY(Field = 16)
		float transmissionNormalScale{ 0.3f };

		/** アルベドの掛け方(kSubsurfaceAlbedoMode*)。 */
		ZNPROPERTY(Field = 17)
		uint8_t albedoMode{ kSubsurfaceAlbedoModePost };
	};
}
