#pragma once
#include <ZnAsset/ProductBlob.h>
#include <ZnCore/Misc/Guid.h>
#include <ZnCore/Reflection/TypeInfo.h> // ZNSTRUCT/ZNPROPERTY マーカー(product 宣言)
#include <cstdint>

namespace zen
{
	/**
	* シーケンス(カットシーン)product の wire 宣言(CutsceneModel.md §2-1/2-9。この POD 宣言 = レイアウトの単一真実)。
	* 書き手は C#(SequenceCooker → 生成 SequenceProductWriter)、読み手はランタイムの評価器(純関数。§3-3 以降)。
	*
	* ランタイムが読むのは「バインディング表 + tick 昇順キー列の平坦なトラック配列」だけ:
	* - 時間は int64 tick(シーケンスのレート基準)。秒への変換は再生側が 1 回だけ行う。
	* - span 要素はネスト span を持てない(ProductBlob の 1 段 tail 規約)ので、カーブ→キーの階層は
	*   **索引範囲**で表す: track.curveStart → curves[i].keyStart/keyCount → keys[]。
	* - トラック語彙は固定 6 種(CameraCut / Transform / Property / AnimClip / Event / Visibility)。
	* - 書き込み先マニフェスト(writeTargets)は cook 時に列挙済み = 評価せずに復元対象が分かる(§2-6)。
	*/

	/** バインディングスロット(トラックからは u16 index で参照)。 */
	ZNSTRUCT(Product)
	struct SequenceProductBinding final
	{
		/** Possessable: レベル側 SequenceBindingComponent の Guid。Spawnable: 未使用(ゼロ)。 */
		ZNPROPERTY(Field = 1)
		Guid bindingGuid{};

		/** Spawnable: 生成する Prefab の identity。Possessable: ゼロ。 */
		ZNPROPERTY(Field = 2)
		Guid prefab{};

		/** 表示名(診断用。解決には使わない)。 */
		ZNPROPERTY(Field = 3)
		ProductStringRef name{};

		/** 0 = Possessable / 1 = Spawnable。 */
		ZNPROPERTY(Field = 4)
		uint8_t kind{ 0 };
	};

	/** カーブのキー。傾きは「値 / 秒」。interp = 0 Step / 1 Linear / 2 Cubic(次のキーまでの区間)。 */
	ZNSTRUCT(Product)
	struct SequenceProductKey final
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
	};

	/** スカラカーブ 1 本 = keys[keyStart .. keyStart+keyCount)。外挿: 0 Constant / 1 Linear / 2 Cycle / 3 CycleWithOffset / 4 Oscillate。 */
	ZNSTRUCT(Product)
	struct SequenceProductCurve final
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

	/** カメラカット区間 [start, end)。区間内はスロットのカメラが有効(重なりなし・start 昇順)。 */
	ZNSTRUCT(Product)
	struct SequenceProductCameraCut final
	{
		ZNPROPERTY(Field = 1)
		int64_t start{ 0 };

		ZNPROPERTY(Field = 2)
		int64_t end{ 0 };

		ZNPROPERTY(Field = 3)
		uint16_t slot{ 0 };
	};

	/**
	* Transform トラック: curves[curveStart .. +9) = 位置 xyz / 回転(オイラー角・度・xyz) / スケール xyz。
	* 回転は評価後にクォータニオンへ変換して TransformComponent へ書く(オーサリングはオイラー角)。
	*/
	ZNSTRUCT(Product)
	struct SequenceProductTransformTrack final
	{
		ZNPROPERTY(Field = 1)
		uint16_t slot{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t curveStart{ 0 };
	};

	/**
	* Property トラック: componentTypeId/fieldId は名前の FNV-1a(HashReflectedName と同値)を cook が焼く
	* = ランタイムに文字列検索は無い。valueKind: 0 Float(1 本) / 1 Vector3(3 本) / 2 Bool(1 本・ステップ) /
	* 3 Enum(1 本・ステップ・整数) / 4 Color(4 本)。書き込みは ComponentFieldAccess 経由。
	*/
	ZNSTRUCT(Product)
	struct SequenceProductPropertyTrack final
	{
		ZNPROPERTY(Field = 1)
		uint16_t slot{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t componentTypeId{ 0 };

		ZNPROPERTY(Field = 3)
		uint32_t fieldId{ 0 };

		ZNPROPERTY(Field = 4)
		uint8_t valueKind{ 0 };

		ZNPROPERTY(Field = 5)
		uint32_t curveStart{ 0 };

		ZNPROPERTY(Field = 6)
		uint32_t curveCount{ 0 };

		/** "Component.field"(診断用。解決には使わない)。 */
		ZNPROPERTY(Field = 7)
		ProductStringRef path{};
	};

	/** アニメクリップ区間 [start, end)。シーケンス tick がクリップ時刻を駆動する(clipStartTick + (tick - start) * rate)。 */
	ZNSTRUCT(Product)
	struct SequenceProductAnimClipSection final
	{
		ZNPROPERTY(Field = 1)
		int64_t start{ 0 };

		ZNPROPERTY(Field = 2)
		int64_t end{ 0 };

		ZNPROPERTY(Field = 3)
		Guid clip{};

		ZNPROPERTY(Field = 4)
		int64_t clipStartTick{ 0 };

		ZNPROPERTY(Field = 5)
		float rate{ 1.0f };

		ZNPROPERTY(Field = 6)
		uint16_t slot{ 0 };

		ZNPROPERTY(Field = 7)
		uint8_t loop{ 0 };
	};

	/** イベント(tick 昇順)。発火規則は AnimationModel §2-6(ループ展開・大 dt 全発火・seek 非発火)。 */
	ZNSTRUCT(Product)
	struct SequenceProductEvent final
	{
		ZNPROPERTY(Field = 1)
		int64_t tick{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t nameHash{ 0 };

		ZNPROPERTY(Field = 3)
		ProductStringRef name{};

		/** 0xFFFF = シーケンス全体のイベント(スロット無し)。 */
		ZNPROPERTY(Field = 4)
		uint16_t slot{ 0xFFFFu };
	};

	/** 可視区間 [start, end)。区間内 = active、外 = inactive。 */
	ZNSTRUCT(Product)
	struct SequenceProductVisibilitySection final
	{
		ZNPROPERTY(Field = 1)
		int64_t start{ 0 };

		ZNPROPERTY(Field = 2)
		int64_t end{ 0 };

		ZNPROPERTY(Field = 3)
		uint16_t slot{ 0 };
	};

	/**
	* 書き込み先マニフェスト(§2-6)。kind: 0 ComponentField(componentTypeId/fieldId 有効) / 1 Transform /
	* 2 Visibility(EntityActive) / 3 Animation(AnimationChannel) / 4 Camera(slot 無し)。
	*/
	ZNSTRUCT(Product)
	struct SequenceProductWriteTarget final
	{
		ZNPROPERTY(Field = 1)
		uint32_t componentTypeId{ 0 };

		ZNPROPERTY(Field = 2)
		uint32_t fieldId{ 0 };

		ZNPROPERTY(Field = 3)
		uint16_t slot{ 0 };

		ZNPROPERTY(Field = 4)
		uint8_t kind{ 0 };
	};

	// CsWriter: 書き手は C#(SequenceCooker → 生成 SequenceProductWriter)。
	ZNSTRUCT(Product, CsWriter)
	struct SequenceProduct final
	{
		/** レート(有理)。tick / (num/den) = 秒。 */
		ZNPROPERTY(Field = 1)
		uint32_t rateNumerator{ 30 };

		ZNPROPERTY(Field = 2)
		uint32_t rateDenominator{ 1 };

		/** シーケンス長(tick)。 */
		ZNPROPERTY(Field = 3)
		int64_t duration{ 0 };

		ZNPROPERTY(Field = 4)
		ProductSpan<SequenceProductBinding> bindings{};

		ZNPROPERTY(Field = 5)
		ProductSpan<SequenceProductCameraCut> cameraCuts{};

		ZNPROPERTY(Field = 6)
		ProductSpan<SequenceProductTransformTrack> transformTracks{};

		ZNPROPERTY(Field = 7)
		ProductSpan<SequenceProductPropertyTrack> propertyTracks{};

		ZNPROPERTY(Field = 8)
		ProductSpan<SequenceProductAnimClipSection> animClipSections{};

		ZNPROPERTY(Field = 9)
		ProductSpan<SequenceProductEvent> events{};

		ZNPROPERTY(Field = 10)
		ProductSpan<SequenceProductVisibilitySection> visibilitySections{};

		ZNPROPERTY(Field = 11)
		ProductSpan<SequenceProductCurve> curves{};

		ZNPROPERTY(Field = 12)
		ProductSpan<SequenceProductKey> keys{};

		ZNPROPERTY(Field = 13)
		ProductSpan<SequenceProductWriteTarget> writeTargets{};
	};
}
