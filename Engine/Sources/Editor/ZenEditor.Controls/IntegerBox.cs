using System;
using System.Globalization;
using System.Numerics;
using Avalonia;
using Avalonia.Input;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 整数の数値入力の共通部分。値・範囲・ステップを整数の型のまま扱い、double を経由しない(2^53 を超えても丸まらない)。
    /// スクラブは「何段動いたか」を整数で数え、型の範囲で飽和させる。直接編集は整数の字面を正確に読み、
    /// それ以外は四則演算として評価して、結果が正確に表せる整数(|値| ≤ 2^53)のときだけ受ける。
    /// </summary>
    public abstract class IntegerBoxBase<T> : NumericBox<T> where T : struct, IBinaryInteger<T>, IMinMaxValue<T>
    {
        /// <summary>double で正確に表せる整数の上限(2^53)。式の結果をこれを超えて受けない。</summary>
        private const double MaxExactDouble = 9007199254740992.0;

        static IntegerBoxBase()
        {
            IncrementProperty.OverrideDefaultValue<IntegerBoxBase<T>>(0.25);
        }

        protected IntegerBoxBase()
        {
            OnValueOrFormatChanged();
        }

        protected override bool TryParse(string text, out T value)
        {
            string trimmed = text.Trim();
            if (T.TryParse(trimmed, NumberStyles.Integer, CultureInfo.InvariantCulture, out value))
            {
                return true;
            }
            if (NumericExpression.Evaluate(trimmed) is { } result
                && result == Math.Floor(result) && Math.Abs(result) <= MaxExactDouble)
            {
                Int128 exact = (Int128)result;
                if (exact >= Int128.CreateTruncating(T.MinValue) && exact <= Int128.CreateTruncating(T.MaxValue))
                {
                    value = T.CreateTruncating(exact);
                    return true;
                }
            }
            value = T.Zero;
            return false;
        }

        protected override string Format(T value) =>
            value.ToString(string.IsNullOrEmpty(FormatString) ? null : FormatString, CultureInfo.InvariantCulture);

        /// <summary>
        /// 64 ビットの範囲を確実に超える段数(2^66)。変位の段数をここで頭打ちにして、以後の Int128 の掛け算・足し算を溢れさせない。
        /// </summary>
        private static readonly Int128 StepLimit = Int128.One << 66;

        protected override T Offset(T start, double offset, KeyModifiers modifiers)
        {
            Int128 s = Int128.CreateTruncating(start);
            if (modifiers.HasFlag(KeyModifiers.Control) && Step > T.One)
            {
                return Saturate(SnapToNearestMultiple(s, offset, Int128.CreateTruncating(Step)));
            }
            return AddSaturating(s, RoundHalfToEven(s, offset));
        }

        protected override T StepFrom(T basis, int direction, double multiplier)
        {
            // 倍率は 10 の累乗(Shift ×10・Ctrl ×0.1)。Step を double にせず整数のまま掛け・割りし、1 以上に丸める(Ctrl でも 1 は動く)。
            Int128 step = Int128.CreateTruncating(Step);
            int exponent = (int)Math.Round(Math.Log10(multiplier));
            for (int i = 0; i < exponent; i++)
            {
                step *= 10;
            }
            for (int i = 0; i > exponent; i--)
            {
                step = DivideHalfToEven(step, 10);
            }
            return AddSaturating(Int128.CreateTruncating(basis), direction * Int128.Max(Int128.One, step));
        }

        protected override double Distance(T from, T to) =>
            (double)(Int128.CreateTruncating(to) - Int128.CreateTruncating(from));

        /// <summary>
        /// start + offset を整数へ偶数丸めしたときの、start からの段数(小数がちょうど 0.5 なら結果が偶数になる側)。
        /// 64 ビットの範囲を超える変位は <see cref="StepLimit"/> で頭打ち。
        /// </summary>
        private static Int128 RoundHalfToEven(Int128 start, double offset)
        {
            double floor = Math.Floor(offset);
            Int128 steps = ClampSteps(floor, StepLimit);
            double fraction = offset - floor;
            if (fraction > 0.5 || (fraction == 0.5 && !Int128.IsEvenInteger(start + steps)))
            {
                steps += 1;
            }
            return steps;
        }

        /// <summary>
        /// start + offset に最も近い step の倍数(真ん中ちょうどなら倍数の番号が偶数の側)。変位の小数を残したまま判定し
        /// (先に整数へ丸めると、境界の手前で次の倍数へ吸着してしまう)、double を使うのは変位の小数部だけ(大きな値・Step でも精度を落とさない)。
        /// </summary>
        private static Int128 SnapToNearestMultiple(Int128 start, double offset, Int128 step)
        {
            double floor = Math.Floor(offset);
            double fraction = offset - floor; // 0 ≤ fraction < 1
            Int128 whole = start + ClampSteps(floor, StepLimit);
            (Int128 quotient, Int128 remainder) = Int128.DivRem(whole, step);
            if (remainder < 0)
            {
                quotient -= 1; // 床へそろえる(余りを 0 ≤ remainder < step にする)
                remainder += step;
            }
            // 倍数の間での位置 (remainder + fraction) と、半分 (step / 2) を、2 倍して整数で比べる。
            Int128 gap = step - remainder * 2; // > 0 なら下の倍数の側、ただし fraction の分(< 2)を考える
            int comparison = gap > 1 ? -1
                : gap < 0 ? 1
                : gap == 0 ? (fraction > 0.0 ? 1 : 0)
                : (2.0 * fraction).CompareTo(1.0); // gap == 1
            if (comparison > 0 || (comparison == 0 && !Int128.IsEvenInteger(quotient)))
            {
                quotient += 1;
            }
            return quotient * step;
        }

        private static Int128 DivideHalfToEven(Int128 value, Int128 divisor)
        {
            (Int128 quotient, Int128 remainder) = Int128.DivRem(value, divisor);
            Int128 twice = Int128.Abs(remainder) * 2;
            if (twice > divisor || (twice == divisor && !Int128.IsEvenInteger(quotient)))
            {
                quotient += value < 0 ? -1 : 1;
            }
            return quotient;
        }

        private static Int128 ClampSteps(double steps, Int128 limit) => Int128.Clamp(Int128.CreateSaturating(steps), -limit, limit);

        /// <summary>value + delta を型の範囲で飽和させる。範囲の残りと比べてから足すので、Int128 の足し算も溢れない。</summary>
        private static T AddSaturating(Int128 value, Int128 delta)
        {
            Int128 max = Int128.CreateTruncating(T.MaxValue);
            Int128 min = Int128.CreateTruncating(T.MinValue);
            if (delta > 0 && delta > max - value)
            {
                return T.MaxValue;
            }
            if (delta < 0 && delta < min - value)
            {
                return T.MinValue;
            }
            return T.CreateTruncating(value + delta);
        }

        private static T Saturate(Int128 value) => T.CreateSaturating(value);
    }

    /// <summary>符号付きの整数(long。8〜64 ビットの符号付き・32 ビット以下の符号なしの値も、範囲を入れて使う)の数値入力。</summary>
    public class IntegerBox : IntegerBoxBase<long>
    {
    }

    /// <summary>64 ビットの符号なしの整数(ulong。上半分も正確に扱う)の数値入力。</summary>
    public class UnsignedIntegerBox : IntegerBoxBase<ulong>
    {
    }
}
