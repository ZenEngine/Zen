#pragma once
#include <ZnCore/Containers/Span.h>
#include <algorithm>
#include <cmath>
#include <cstddef>
#include <cstdint>

namespace zen::curves
{
	/**
	* キーカーブの評価(純関数・状態なし)。ランタイム唯一の評価器で、エディタの参照実装
	* (ZenEditor.Controls/Curves/CurveMath.cs + CookedFloatCurve.Evaluate)と**演算順まで一致**させる
	* (精度の型も揃える: 時刻と Hermite は double、値・傾きは float)。
	*
	* キー型は `tick`(int64)/ `value` / `tanIn` / `tanOut`(float, 値/秒)/ `interp`(u8)を持つ任意の POD
	* (CurveProductKey / SequenceProductKey)。`weightMode` / `tanInWeight` / `tanOutWeight` を持つ型は重み付きタンジェントも
	* 評価する(持たない型は常に重み無し)。キー列は tick 昇順・同時刻なしが前提(ロード側が検証する)。
	* 共有資源から呼ばれるので前回区間のヒントは持たず、二分探索のみ。
	*/

	/** 補間(次のキーまでの区間。wire 値)。 */
	enum class Interpolation : uint8_t
	{
		Constant = 0,
		Linear = 1,
		Cubic = 2,
	};

	/** 範囲外の振る舞い(wire 値)。 */
	enum class Extrapolation : uint8_t
	{
		Constant = 0,
		Linear = 1,
		Cycle = 2,
		CycleWithOffset = 3,
		Oscillate = 4,
	};

	/** 重み付きの側(フラグ・wire 値)。 */
	inline constexpr uint8_t kWeightIn{ 1 };
	inline constexpr uint8_t kWeightOut{ 2 };
	inline constexpr uint8_t kWeightMask{ kWeightIn | kWeightOut };

	/** 重み付きの逆算(時刻 → Bezier パラメータ)の最大反復回数。C# 参照実装(CurveMath.WeightedSolveIterations)と同じ。 */
	inline constexpr int kWeightedSolveIterations{ 24 };

	inline constexpr uint8_t kInterpolationCount{ 3 };
	inline constexpr uint8_t kExtrapolationCount{ 5 };

	/** 有理レート(tick / (numerator/denominator) = 秒)。 */
	struct Rate final
	{
		uint32_t numerator{ 1000 };
		uint32_t denominator{ 1 };

		[[nodiscard]] bool IsValid() const noexcept { return numerator > 0 && denominator > 0; }
		[[nodiscard]] double TicksToSeconds(double ticks) const noexcept
		{
			return ticks * static_cast<double>(denominator) / static_cast<double>(numerator);
		}
		[[nodiscard]] double SecondsToTicks(double seconds) const noexcept
		{
			return seconds * static_cast<double>(numerator) / static_cast<double>(denominator);
		}
	};

	/** 1 区間の評価。u ∈ [0,1]、segmentSeconds = 区間長(秒)。接線 = 傾き × 区間秒。 */
	[[nodiscard]] inline float EvaluateSegment(
		Interpolation interpolation, float v0, float outSlope0, float v1, float inSlope1, double segmentSeconds, double u) noexcept
	{
		switch (interpolation)
		{
		case Interpolation::Constant:
			return v0;
		case Interpolation::Linear:
			return static_cast<float>(v0 + (v1 - v0) * u);
		default:
		{
			const double m0{ outSlope0 * segmentSeconds };
			const double m1{ inSlope1 * segmentSeconds };
			const double u2{ u * u };
			const double u3{ u2 * u };
			const double h00{ 2 * u3 - 3 * u2 + 1 };
			const double h10{ u3 - 2 * u2 + u };
			const double h01{ -2 * u3 + 3 * u2 };
			const double h11{ u3 - u2 };
			return static_cast<float>(h00 * v0 + h10 * m0 + h01 * v1 + h11 * m1);
		}
		}
	}

	/**
	* 重み付き 3 次区間。区間を (秒, 値) 平面の 3 次 Bezier とみなす: 制御点は
	* P0=(0,v0)・P1=(a, v0+outSlope0·a)・P2=(T-b, v1-inSlope1·b)・P3=(T,v1)。
	* a / b = 出側 / 入側ハンドルの水平長(秒)。負値・NaN(重み無しの側)は T/3、それ以外は T で頭打ち
	* (両方 ≤ T なら時間方向が単調 = 時刻に対して値が一意)。a=b=T/3 のとき 3 次エルミートと同じ曲線になる。
	* 時刻 → パラメータ s は Newton 法 + 二分法(固定回数・C# と同じ演算順)で解く。
	*/
	[[nodiscard]] inline float EvaluateWeightedSegment(
		float v0, float outSlope0, double outHandleSeconds, float v1, float inSlope1, double inHandleSeconds,
		double segmentSeconds, double u) noexcept
	{
		const double T{ segmentSeconds };
		const double a{ !(outHandleSeconds >= 0.0) ? T / 3 : (std::min)(outHandleSeconds, T) };
		const double b{ !(inHandleSeconds >= 0.0) ? T / 3 : (std::min)(inHandleSeconds, T) };
		const double x{ u * T };

		// X(s) = c3 s^3 + c2 s^2 + c1 s(P0.x = 0, P3.x = T)
		const double c1{ 3 * a };
		const double c2{ 3 * (T - b) - 6 * a };
		const double c3{ 3 * a + 3 * b - 2 * T };
		double s{ u };
		double lo{ 0.0 };
		double hi{ 1.0 };
		const double tolerance{ 1e-9 * T };
		for (int i = 0; i < kWeightedSolveIterations; ++i)
		{
			const double fx{ ((c3 * s + c2) * s + c1) * s - x };
			if (std::abs(fx) <= tolerance)
			{
				break;
			}
			if (fx > 0)
			{
				hi = s;
			}
			else
			{
				lo = s;
			}
			const double d{ (3 * c3 * s + 2 * c2) * s + c1 };
			double next{ d > 0 ? s - fx / d : -1.0 };
			if (!(next > lo && next < hi))
			{
				next = 0.5 * (lo + hi);
			}
			s = next;
		}

		const double y1{ v0 + outSlope0 * a };
		const double y2{ v1 - inSlope1 * b };
		const double r{ 1 - s };
		return static_cast<float>(r * r * r * v0 + 3 * r * r * s * y1 + 3 * r * s * s * y2 + s * s * s * v1);
	}

	/** キー型が重み付きタンジェントを持つか。 */
	template<class TKey>
	concept WeightedKey = requires(const TKey& k) { k.weightMode; k.tanInWeight; k.tanOutWeight; };

	/**
	* 範囲外の tick を外挿規則でキー範囲 [first,last] へ写す。cycles = CycleWithOffset の周回数。
	* Constant / Linear は写さない(呼び出し側が端の値/傾きで処理する)。
	*/
	[[nodiscard]] inline double WrapTick(Extrapolation mode, double tick, int64_t first, int64_t last, int64_t& cycles) noexcept
	{
		cycles = 0;
		const int64_t len{ last - first };
		if (len <= 0 || (tick >= static_cast<double>(first) && tick <= static_cast<double>(last)))
		{
			return tick;
		}
		switch (mode)
		{
		case Extrapolation::Cycle:
		case Extrapolation::CycleWithOffset:
		{
			const double rel{ tick - static_cast<double>(first) };
			const double c{ std::floor(rel / static_cast<double>(len)) };
			cycles = static_cast<int64_t>(c);
			return static_cast<double>(first) + (rel - c * static_cast<double>(len));
		}
		case Extrapolation::Oscillate:
		{
			const double rel{ tick - static_cast<double>(first) };
			const double period{ 2.0 * static_cast<double>(len) };
			double m{ rel - std::floor(rel / period) * period }; // [0, 2len)
			if (m > static_cast<double>(len))
			{
				m = period - m;
			}
			return static_cast<double>(first) + m;
		}
		default:
			return tick;
		}
	}

	/** tick を含む区間の先頭(keys[i].tick ≤ tick < keys[i+1].tick)。最初のキーより前は -1、最後以降は n-1。 */
	template<class TKey>
	[[nodiscard]] ptrdiff_t FindSegment(Span<const TKey> keys, double tick) noexcept
	{
		const ptrdiff_t n{ static_cast<ptrdiff_t>(keys.size()) };
		if (n == 0 || tick < static_cast<double>(keys[0].tick))
		{
			return -1;
		}
		if (tick >= static_cast<double>(keys[n - 1].tick))
		{
			return n - 1;
		}
		ptrdiff_t lo{ 0 };
		ptrdiff_t hi{ n - 1 };
		while (hi - lo > 1)
		{
			const ptrdiff_t mid{ (lo + hi) >> 1 };
			if (static_cast<double>(keys[mid].tick) <= tick)
			{
				lo = mid;
			}
			else
			{
				hi = mid;
			}
		}
		return lo;
	}

	/** キー列 1 本を tick で評価する(キー無し = 0、1 キー = その値)。 */
	template<class TKey>
	[[nodiscard]] float Evaluate(Span<const TKey> keys, Extrapolation pre, Extrapolation post, Rate rate, double tick) noexcept
	{
		const size_t n{ keys.size() };
		if (n == 0)
		{
			return 0.0f;
		}
		if (n == 1)
		{
			return keys[0].value;
		}
		const TKey& firstKey{ keys[0] };
		const TKey& lastKey{ keys[n - 1] };
		const int64_t first{ firstKey.tick };
		const int64_t last{ lastKey.tick };

		if (tick < static_cast<double>(first))
		{
			if (pre == Extrapolation::Constant)
			{
				return firstKey.value;
			}
			if (pre == Extrapolation::Linear)
			{
				return static_cast<float>(firstKey.value + firstKey.tanIn * rate.TicksToSeconds(tick - static_cast<double>(first)));
			}
		}
		else if (tick > static_cast<double>(last))
		{
			if (post == Extrapolation::Constant)
			{
				return lastKey.value;
			}
			if (post == Extrapolation::Linear)
			{
				return static_cast<float>(lastKey.value + lastKey.tanOut * rate.TicksToSeconds(tick - static_cast<double>(last)));
			}
		}
		const Extrapolation mode{ tick < static_cast<double>(first) ? pre : post };
		int64_t cycles{ 0 };
		const double t{ WrapTick(mode, tick, first, last, cycles) };
		const float offset{ mode == Extrapolation::CycleWithOffset
			? static_cast<float>(cycles) * (lastKey.value - firstKey.value) : 0.0f };

		const ptrdiff_t i{ FindSegment(keys, t) };
		if (i < 0)
		{
			return firstKey.value + offset;
		}
		if (i >= static_cast<ptrdiff_t>(n) - 1)
		{
			return lastKey.value + offset;
		}
		const TKey& k0{ keys[static_cast<size_t>(i)] };
		const TKey& k1{ keys[static_cast<size_t>(i) + 1] };
		const double segTicks{ static_cast<double>(k1.tick - k0.tick) };
		if (!(segTicks > 0.0))
		{
			return k0.value + offset; // 並びが壊れたキー列(検証を通らない埋め込みカーブ)でもゼロ除算・NaN にしない
		}
		const double u{ (t - static_cast<double>(k0.tick)) / segTicks };
		if constexpr (WeightedKey<TKey>)
		{
			const bool outWeighted{ (k0.weightMode & kWeightOut) != 0 };
			const bool inWeighted{ (k1.weightMode & kWeightIn) != 0 };
			if (static_cast<Interpolation>(k0.interp) == Interpolation::Cubic && (outWeighted || inWeighted))
			{
				return EvaluateWeightedSegment(k0.value, k0.tanOut, outWeighted ? static_cast<double>(k0.tanOutWeight) : -1.0,
					k1.value, k1.tanIn, inWeighted ? static_cast<double>(k1.tanInWeight) : -1.0,
					rate.TicksToSeconds(segTicks), u) + offset;
			}
		}
		return EvaluateSegment(static_cast<Interpolation>(k0.interp), k0.value, k0.tanOut, k1.value, k1.tanIn,
			rate.TicksToSeconds(segTicks), u) + offset;
	}
}
