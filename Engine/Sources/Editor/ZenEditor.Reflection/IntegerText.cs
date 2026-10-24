using System.Globalization;
using System.Numerics;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 整数の文字列(<c>12297829382473034410</c> / <c>1.0</c> / <c>1e3</c> / <c>.1e1</c>)を、double を経由せずに整数型の値へ読む。
    /// 戻り値は <see cref="PropertyValue"/> の整数の表現(long。UInt64 の上半分は 2 の補数のビットパターン)。
    /// </summary>
    public static class IntegerText
    {
        /// <summary>64 ビットの整数の最大の桁数(2^64 - 1 は 20 桁)。これより桁が多い整数は必ず範囲外。</summary>
        private const int MaxIntegerDigits = 20;

        /// <summary>指数の桁数の上限。これより長い指数は、0 でない値なら必ず範囲外か整数でない(long へ読むときに溢れさせない)。</summary>
        private const int MaxExponentDigits = 9;

        /// <summary>
        /// text を type の整数として読む。整数でない(小数部が 0 でない)・型の範囲(UInt64 は 0..2^64-1、それ以外は long の範囲)を
        /// 超える・数として読めないときは false(例外は投げない)。8〜32 ビットの幅の検査は呼び出し側(<see cref="ZnTypeRef.TryGetIntegerRange"/>)。
        /// 字面の仮数と指数から正確に計算するので、丸めて整数にしてしまうことは無い(<c>1e-29</c> は false)。
        /// </summary>
        public static bool TryParse(string? text, IntegerType type, out long value)
        {
            value = 0;
            if (!TryScan(text?.Trim() ?? string.Empty, out bool negative, out string integerDigits, out string fractionDigits, out long exponent))
            {
                return false;
            }

            // 有効数字(先頭と末尾の 0 を除く)と、その 10 の指数に直す: 値 = significand × 10^exponent。
            string significand = (integerDigits + fractionDigits).TrimStart('0');
            exponent -= fractionDigits.Length;
            int trailingZeros = significand.Length - significand.TrimEnd('0').Length;
            significand = significand[..^trailingZeros];
            exponent += trailingZeros;

            BigInteger number = BigInteger.Zero;
            if (significand.Length > 0)
            {
                if (exponent < 0 || significand.Length + exponent > MaxIntegerDigits)
                {
                    return false; // 小数点より下に 0 でない桁が残る = 整数でない / 桁が多すぎる = 範囲外
                }
                number = BigInteger.Parse(significand, CultureInfo.InvariantCulture) * BigInteger.Pow(10, (int)exponent);
            }
            if (negative)
            {
                number = -number;
            }

            if (type == IntegerType.UInt64)
            {
                if (number.Sign < 0 || number > ulong.MaxValue)
                {
                    return false;
                }
                value = unchecked((long)(ulong)number);
                return true;
            }
            if (number < long.MinValue || number > long.MaxValue)
            {
                return false;
            }
            value = (long)number;
            return true;
        }

        /// <summary>
        /// 符号・整数部・小数部・指数に分ける。形は <c>[+-] 数字* [. 数字*] [(e|E) [+-] 数字+]</c>(数字は ASCII の 0-9 だけ、
        /// 整数部か小数部に 1 桁以上)。指数は先頭の 0 を除いて <see cref="MaxExponentDigits"/> 桁まで(それより長ければ false)。
        /// </summary>
        private static bool TryScan(string text, out bool negative, out string integerDigits, out string fractionDigits, out long exponent)
        {
            int i = 0;
            negative = TakeSign(text, ref i);
            integerDigits = TakeDigits(text, ref i);
            fractionDigits = string.Empty;
            exponent = 0;
            if (i < text.Length && text[i] == '.')
            {
                i++;
                fractionDigits = TakeDigits(text, ref i);
            }
            if (integerDigits.Length == 0 && fractionDigits.Length == 0)
            {
                return false;
            }
            if (i < text.Length && text[i] is 'e' or 'E')
            {
                i++;
                bool negativeExponent = TakeSign(text, ref i);
                string exponentDigits = TakeDigits(text, ref i);
                if (exponentDigits.Length == 0)
                {
                    return false; // 1e / 1e+ のように指数の数字が無い
                }
                exponentDigits = exponentDigits.TrimStart('0');
                if (exponentDigits.Length > MaxExponentDigits)
                {
                    return false;
                }
                exponent = exponentDigits.Length == 0 ? 0 : long.Parse(exponentDigits, CultureInfo.InvariantCulture);
                if (negativeExponent)
                {
                    exponent = -exponent;
                }
            }
            return i == text.Length;
        }

        /// <summary>i の位置の符号を読み進める。負なら true。</summary>
        private static bool TakeSign(string text, ref int i)
        {
            if (i < text.Length && text[i] is '+' or '-')
            {
                return text[i++] == '-';
            }
            return false;
        }

        /// <summary>i の位置から ASCII の数字が続く間を読み進め、その文字列を返す。</summary>
        private static string TakeDigits(string text, ref int i)
        {
            int start = i;
            while (i < text.Length && text[i] is >= '0' and <= '9')
            {
                i++;
            }
            return text[start..i];
        }
    }
}
