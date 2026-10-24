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

        protected override T Offset(T start, double offset, KeyModifiers modifiers)
        {
            T value = AddSaturating(start, RoundToSteps(offset));
            if (modifiers.HasFlag(KeyModifiers.Control) && Step > T.One)
            {
                value = SnapToMultiple(value, Step); // Ctrl = Step の倍数へ吸着
            }
            return value;
        }

        protected override T StepFrom(T basis, int direction, double multiplier)
        {
            // 倍率をかけたステップは 1 以上の整数に丸める(Ctrl ×0.1 でも 1 は動く)。
            Int128 step = Int128.Max(Int128.One, RoundToSteps(double.CreateTruncating(Step) * multiplier));
            return AddSaturating(basis, direction * step);
        }

        protected override double Distance(T from, T to) =>
            (double)(Int128.CreateTruncating(to) - Int128.CreateTruncating(from));

        /// <summary>値の単位の変位(double)を、整数の段数にする(64 ビットの範囲を超える分は飽和)。</summary>
        private static Int128 RoundToSteps(double offset) => Int128.CreateSaturating(Math.Round(offset));

        /// <summary>value + delta を型の範囲で飽和させる(64 ビットの端でも溢れない)。</summary>
        private static T AddSaturating(T value, Int128 delta) => T.CreateSaturating(Int128.CreateTruncating(value) + delta);

        private static T SnapToMultiple(T value, T step)
        {
            Int128 v = Int128.CreateTruncating(value);
            Int128 s = Int128.CreateTruncating(step);
            Int128 snapped = Int128.DivRem(v + (v >= 0 ? s / 2 : -s / 2), s).Quotient * s;
            return T.CreateSaturating(snapped);
        }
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
