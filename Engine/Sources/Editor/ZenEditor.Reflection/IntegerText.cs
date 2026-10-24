using System.Numerics;
using System.Text.RegularExpressions;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 整数の文字列(<c>12297829382473034410</c> / <c>1.0</c> / <c>1e3</c> / <c>.1e1</c>)を、double を経由せずに整数型の値へ読む。
    /// 戻り値は <see cref="PropertyValue"/> の整数の表現(long。UInt64 の上半分は 2 の補数のビットパターン)。
    /// </summary>
    public static partial class IntegerText
    {
        /// <summary>64 ビットの整数の最大の桁数(2^64 - 1 は 20 桁)。これより桁が多い整数は必ず範囲外。</summary>
        private const int MaxIntegerDigits = 20;

        /// <summary>
        /// text を type の整数として読む。整数でない(小数部が 0 でない)・型の範囲(UInt64 は 0..2^64-1、それ以外は long の範囲)を
        /// 超える・数として読めないときは false(例外は投げない)。8〜32 ビットの幅の検査は呼び出し側(<see cref="ZnTypeRef.TryGetIntegerRange"/>)。
        /// 字面の仮数と指数から正確に計算するので、丸めて整数にしてしまうことは無い(<c>1e-29</c> は false)。
        /// </summary>
        public static bool TryParse(string? text, IntegerType type, out long value)
        {
            value = 0;
            Match match = NumberPattern().Match(text?.Trim() ?? string.Empty);
            if (!match.Success || !TryGetExponent(match.Groups["exponent"].Value, out long exponent))
            {
                return false;
            }
            string fraction = match.Groups["fraction"].Value;
            // 有効数字(先頭と末尾の 0 を除く)と、その 10 の指数に直す: 値 = significand × 10^exponent。
            string significand = (match.Groups["integer"].Value + fraction).TrimStart('0');
            exponent -= fraction.Length;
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
                number = BigInteger.Parse(significand) * BigInteger.Pow(10, (int)exponent);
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

        /// <summary>指数の字面を long で読む(int の端でも溢れない)。桁が多すぎて long にも入らない指数は false。</summary>
        private static bool TryGetExponent(string text, out long exponent)
        {
            exponent = 0;
            return text.Length == 0 || long.TryParse(text, System.Globalization.NumberStyles.AllowLeadingSign,
                System.Globalization.CultureInfo.InvariantCulture, out exponent) && exponent is > -1_000_000_000 and < 1_000_000_000;
        }

        // 数字は ASCII の 0-9 だけ(\d は全角数字なども含む)。整数部か小数部のどちらかに 1 桁以上。
        [GeneratedRegex(@"^(?<sign>[+-]?)(?=[0-9]|\.[0-9])(?<integer>[0-9]*)(?:\.(?<fraction>[0-9]*))?(?:[eE](?<exponent>[+-]?[0-9]+))?$",
            RegexOptions.CultureInvariant)]
        private static partial Regex NumberPattern();
    }
}
