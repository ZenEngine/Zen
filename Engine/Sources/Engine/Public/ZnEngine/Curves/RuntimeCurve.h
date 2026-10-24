#pragma once
#include <ZnEngine/EngineApi.h>
#include <ZnEngine/Assets/ResCurve.h>
#include <ZnEngine/Curves/CurveEvaluation.h>
#include <ZnCore/Containers/Array.h>
#include <ZnCore/Math/Color.h>
#include <ZnCore/Math/Vector3.h>
#include <ZnCore/Reflection/TypeInfo.h>

#include <cstdint>

namespace zen
{
	class ResourceManager;

	/**
	* コンポーネントに埋め込むカーブ(Docs/Design/CurveAsset.md §6)。キーをその場に持つか、カーブ資産を参照するかを選べる:
	* `asset` が設定されロード済みならそちらを評価し、無ければ埋め込みのキーを評価する。
	*
	* 評価の入口は 2 つ:
	* - `Evaluate(seconds, resources)` … **通常はこちら**。`asset` の guid を毎回 ResourceManager で引く = 読み込み経路が
	*   guid だけを入れた参照(未解決)でも資産を評価でき、エディタで資産を保存すると再ロード後の新しい世代を拾う(ライブ反映)。
	* - `Evaluate(seconds)` … ResourceManager を持たない呼び出し側用。`asset` が解決済み(ポインタを持つ)ときだけ資産を使う。
	* 評価器はカーブ資産と同じ 1 本(curves::Evaluate)。キーのフィールド名を評価器の要件に合わせてあるので写しは作らない。
	*
	* 読み込み経路(レベル/Prefab/ライブ同期)は setter を通らないので、キー列の整列は前提にできない。評価器は
	* 並びが壊れていても NaN・ゼロ除算にならない(結果は未定義だが安全)。エディタは常に tick 昇順で書く。
	*/

	/** キー 1 つ(フィールドの意味は CurveProductKey と同じ。tangentMode はエディタ専用で評価に使わない)。 */
	ZNSTRUCT()
	struct ZNENGINE_API RuntimeCurveKey final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		int64_t tick{ 0 };
		ZNPROPERTY()
		float value{ 0.0f };
		ZNPROPERTY()
		float tanIn{ 0.0f };
		ZNPROPERTY()
		float tanOut{ 0.0f };
		/** 0 Constant / 1 Linear / 2 Cubic(次のキーまでの区間)。 */
		ZNPROPERTY()
		uint8_t interp{ 2 };
		/** 重み付きの側(bit0 = 入 / bit1 = 出)。重み = ハンドルの水平長(秒)。 */
		ZNPROPERTY()
		uint8_t weightMode{ 0 };
		ZNPROPERTY()
		float tanInWeight{ 0.0f };
		ZNPROPERTY()
		float tanOutWeight{ 0.0f };
		/** 傾きの決め方(エディタ専用: 0 Auto / 1 AutoSmooth / 2 Flat / 3 User / 4 Broken)。ランタイムは読まない。 */
		ZNPROPERTY()
		uint8_t tangentMode{ 0 };
	};

	/** スカラカーブ 1 本(キー列 + 範囲外の振る舞い)。外挿: 0 Constant / 1 Linear / 2 Cycle / 3 CycleWithOffset / 4 Oscillate。 */
	ZNSTRUCT()
	struct ZNENGINE_API RuntimeCurveChannel final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		uint8_t preExtrapolation{ 0 };
		ZNPROPERTY()
		uint8_t postExtrapolation{ 0 };
		ZNPROPERTY()
		TArray<RuntimeCurveKey> keys{};

		/** tick で評価する(キー無し = 0)。外挿の値域外は Constant とみなす。 */
		[[nodiscard]] float Evaluate(curves::Rate rate, double tick) const noexcept;
	};

	/** 埋め込みカーブの時間の刻み(既定 1000/1 = 1ms)。3 型で共通。 */
	struct RuntimeCurveRate final
	{
		[[nodiscard]] static curves::Rate Of(uint32_t numerator, uint32_t denominator) noexcept
		{
			return numerator == 0 || denominator == 0 ? curves::Rate{} : curves::Rate{ .numerator = numerator, .denominator = denominator };
		}
	};

	/** 埋め込みスカラカーブ(カーブ資産 CurveFloat を参照することもできる)。 */
	ZNSTRUCT()
	struct ZNENGINE_API RuntimeFloatCurve final
	{
		ZEN_REFLECT_BODY_VALUE()

		/** 設定されロード済みなら、埋め込みのキーより優先して評価する。 */
		ZNPROPERTY()
		TResourcePtr<ResCurveFloat> asset{};
		ZNPROPERTY()
		uint32_t rateNumerator{ 1000 };
		ZNPROPERTY()
		uint32_t rateDenominator{ 1 };
		ZNPROPERTY()
		RuntimeCurveChannel channel{};

		/** 秒で評価する(資産は解決済みのときだけ使う)。 */
		[[nodiscard]] float Evaluate(float seconds) const noexcept;
		/** 秒で評価する(資産を毎回引く = 未解決の参照・再ロードに追従)。 */
		[[nodiscard]] float Evaluate(float seconds, const ResourceManager& resources) const noexcept;
	};

	/** 埋め込み 3 成分カーブ(X/Y/Z は独立したキー列。カーブ資産 CurveVector を参照することもできる)。 */
	ZNSTRUCT()
	struct ZNENGINE_API RuntimeVectorCurve final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		TResourcePtr<ResCurveVector> asset{};
		ZNPROPERTY()
		uint32_t rateNumerator{ 1000 };
		ZNPROPERTY()
		uint32_t rateDenominator{ 1 };
		ZNPROPERTY()
		RuntimeCurveChannel x{};
		ZNPROPERTY()
		RuntimeCurveChannel y{};
		ZNPROPERTY()
		RuntimeCurveChannel z{};

		[[nodiscard]] Vector3f Evaluate(float seconds) const noexcept;
		[[nodiscard]] Vector3f Evaluate(float seconds, const ResourceManager& resources) const noexcept;
	};

	/** 埋め込み線形 RGBA カーブ(カーブ資産 CurveLinearColor を参照することもできる)。 */
	ZNSTRUCT()
	struct ZNENGINE_API RuntimeLinearColorCurve final
	{
		ZEN_REFLECT_BODY_VALUE()

		ZNPROPERTY()
		TResourcePtr<ResCurveLinearColor> asset{};
		ZNPROPERTY()
		uint32_t rateNumerator{ 1000 };
		ZNPROPERTY()
		uint32_t rateDenominator{ 1 };
		ZNPROPERTY()
		RuntimeCurveChannel r{};
		ZNPROPERTY()
		RuntimeCurveChannel g{};
		ZNPROPERTY()
		RuntimeCurveChannel b{};
		ZNPROPERTY()
		RuntimeCurveChannel a{};

		[[nodiscard]] LinearColor Evaluate(float seconds) const noexcept;
		[[nodiscard]] LinearColor Evaluate(float seconds, const ResourceManager& resources) const noexcept;
	};
}
