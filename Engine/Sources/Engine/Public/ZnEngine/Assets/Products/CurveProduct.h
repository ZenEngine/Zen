#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* カーブ資産(CurveFloat / CurveVector / CurveLinearColor)の共有 product の wire 宣言
	* (Docs/Design/CurveAsset.md。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(CurveCooker → 生成 CurveProductWriter)、読み手は ResCurve*(評価は ZnEngine/Curves/CurveEvaluation.h)。
	*
	* - 3 型で product を共有し、型の区別は封筒の assetTypeId で行う(channelCount = 1 / 3 / 4)。
	* - 時間は int64 tick(資産のレート基準)。秒への変換は評価の入口で 1 回だけ行う。
	* - span 要素はネスト span を持てないので、チャンネル→キーは索引範囲(curves[i].keyStart/keyCount)で表す。
	* - キー列は tick 昇順・同時刻なし(cook が保証し、ロードが検証する)。
	*/

	/**
	* キー。傾きは「値 / 秒」。interp = 0 Constant / 1 Linear / 2 Cubic(次のキーまでの区間)。
	* weightMode = 重み付きの側(bit0 = 入 / bit1 = 出)。tanInWeight / tanOutWeight = ハンドルの水平長(秒・非負)で、
	* 立っている側だけが効く(区間長を超える分は評価時に頭打ち)。
	*/
	ZNSTRUCT(Product)
	struct CurveProductKey final
	{
		ZNPROPERTY(Field = 1)
		int64_t tick{ 0 };

		ZNPROPERTY(Field = 2)
		float value{ 0.0f };

		ZNPROPERTY(Field = 3)
		float tanIn{ 0.0f };

		ZNPROPERTY(Field = 4)
		float tanOut{ 0.0f };

		ZNPROPERTY(Field = 5)
		uint8_t interp{ 2 };

		ZNPROPERTY(Field = 6)
		uint8_t weightMode{ 0 };

		ZNPROPERTY(Field = 7)
		float tanInWeight{ 0.0f };

		ZNPROPERTY(Field = 8)
		float tanOutWeight{ 0.0f };
	};

	/** チャンネル 1 本 = keys[keyStart .. keyStart+keyCount)。外挿: 0 Constant / 1 Linear / 2 Cycle / 3 CycleWithOffset / 4 Oscillate。 */
	ZNSTRUCT(Product)
	struct CurveProductChannel final
	{
		ZNPROPERTY(Field = 1)
		uint32_t keyStart{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t keyCount{ 0 };

		ZNPROPERTY(Field = 3)
		uint8_t preExtrapolation{ 0 };

		ZNPROPERTY(Field = 4)
		uint8_t postExtrapolation{ 0 };
	};

	// CsWriter: 書き手は C#(CurveCooker → 生成 CurveProductWriter)。
	ZNSTRUCT(Product, CsWriter)
	struct CurveProduct final
	{
		/** レート(有理)。tick / (num/den) = 秒。 */
		ZNPROPERTY(Field = 1)
		uint32_t rateNumerator{ 1000 };

		ZNPROPERTY(Field = 2)
		uint32_t rateDenominator{ 1 };

		ZNPROPERTY(Field = 3)
		ProductSpan<CurveProductChannel> channels{};

		ZNPROPERTY(Field = 4)
		ProductSpan<CurveProductKey> keys{};
	};
}
