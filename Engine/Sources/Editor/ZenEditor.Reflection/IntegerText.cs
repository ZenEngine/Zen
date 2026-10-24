using System.Numerics;
using System.Text.RegularExpressions;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 整数の文字列(<c>12297829382473034410</c> / <c>1.0</c> / <c>1e3</c>)を、double を経由せずに整数型の値へ読む。
    /// 戻り値は <see cref="PropertyValue"/> の整数の表現(long。UInt64 の上半分は 2 の補数のビットパターン)。
    /// </summary>
    public static partial class IntegerText
    {
        /// <summary>64 ビットの範囲を超えると分かる 10 の指数(これより大きい指数は、0 でなければ必ず範囲外)。</summary>
        private const int MaxDecimalExponent = 20;

        /// <summary>
        /// text を type の整数として読む。整数でない(小数部が 0 でない)・型の範囲(UInt64 は 0..2^64-1、それ以外は long の範囲)を
        /// 超える・数として読めないときは false。8〜32 ビットの幅の検査は呼び出し側(<see cref="ZnTypeRef.TryGetIntegerRange"/>)。
        /// 字面の仮数と指数から正確に計算するので、丸めて整数にしてしまうことは無い(<c>1e-29</c> は false)。
        /// </summary>
        public static bool TryParse(string? text, IntegerType type, out long value)
        {
            value = 0;
            Match match = NumberPattern().Match(text?.Trim() ?? string.Empty);
            if (!match.Success)
            {
                return false;
            }
            string fraction = match.Groups["fraction"].Value;
            string digits = (match.Groups["integer"].Value + fraction).TrimStart('0');
            if (!int.TryParse(match.Groups["exponent"].Value is { Length: > 0 } e ? e : "0", out int exponent))
            {
                return false; // 指数が int に入らない = 0 でなければ範囲外、0 なら 0 だが、そんな字面は受けない
            }
            exponent -= fraction.Length;

            BigInteger number = digits.Length == 0 ? BigInteger.Zero : BigInteger.Parse(digits);
            if (!number.IsZero)
            {
                if (exponent > MaxDecimalExponent)
                {
                    return false;
                }
                if (exponent >= 0)
                {
                    number *= BigInteger.Pow(10, exponent);
                }
                else
                {
                    // 小数点より下に 0 でない桁が残るなら整数ではない。
                    int scale = -exponent;
                    if (scale > digits.Length)
                    {
                        return false;
                    }
                    BigInteger divisor = BigInteger.Pow(10, scale);
                    if (!(number % divisor).IsZero)
                    {
                        return false;
                    }
                    number /= divisor;
                }
            }
            if (match.Groups["sign"].Value == "-")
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

        [GeneratedRegex(@"^(?<sign>[+-]?)(?<integer>\d+)(?:\.(?<fraction>\d*))?(?:[eE](?<exponent>[+-]?\d+))?$", RegexOptions.CultureInvariant)]
        private static partial Regex NumberPattern();
    }
}
