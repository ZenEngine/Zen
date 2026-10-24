#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* ブレンドスペースのサンプル 1 件(Docs/Design/AnimBlendSpace.md §3)。clip は AnimClip 資産(Hard の依存)。
	*/
	ZNSTRUCT(Product)
	struct AnimBlendSpaceSample final
	{
		ZNPROPERTY(Field = 1)
		Guid clip{};

		/** 軸上の位置。samples は position 昇順・同位置なし(cook が保証し、ロードが検証する)。 */
		ZNPROPERTY(Field = 2)
		float position{ 0.0f };

		/** 再生速度の倍率(正)。 */
		ZNPROPERTY(Field = 3)
		float rate{ 1.0f };
	};

	/**
	* ブレンドスペース資産(Zen.AnimBlendSpace)の product の wire 宣言(この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(AnimBlendSpaceCooker → 生成 AnimBlendSpaceProductWriter)、読み手は ResAnimBlendSpace。
	* 軸の表示名・表示範囲はエディタ専用なので入れない。
	*/
	ZNSTRUCT(Product, CsWriter)
	struct AnimBlendSpaceProduct final
	{
		/** 軸の数。v1 は 1 のみ(2 は予約。1 以外はロード失敗)。 */
		ZNPROPERTY(Field = 1)
		uint8_t dimensions{ 1 };

		/** パラメータの追従の時定数(秒。0 = 即時)。 */
		ZNPROPERTY(Field = 2)
		float parameterSmoothing{ 0.0f };

		/** bit0 = ScaleRateToMatchSpeed(軸を速度と見なし、混ぜた移動速度がパラメータに合うよう再生速度を掛ける)。 */
		ZNPROPERTY(Field = 3)
		uint8_t flags{ 0 };

		ZNPROPERTY(Field = 4)
		float rateScaleMin{ 0.5f };

		ZNPROPERTY(Field = 5)
		float rateScaleMax{ 2.0f };

		ZNPROPERTY(Field = 6)
		ProductSpan<AnimBlendSpaceSample> samples{};
	};

	/** AnimBlendSpaceProduct::flags のビット。 */
	namespace AnimBlendSpaceFlags
	{
		inline constexpr uint8_t kScaleRateToMatchSpeed{ 1u << 0 };
	}
}
