using System.Globalization;

namespace ZenEditor.Reflection
{
    /// <summary>
    /// 整数の文字列(<c>12297829382473034410</c> / <c>1.0</c> / <c>1e3</c>)を、double を経由せずに整数型の値へ読む。
    /// 戻り値は <see cref="PropertyValue"/> の整数の表現(long。UInt64 の上半分は 2 の補数のビットパターン)。
    /// </summary>
    public static class IntegerText
    {
        /// <summary>
        /// text を type の整数として読む。整数でない(小数部がある)・型の範囲(UInt64 は 0..2^64-1、それ以外は long の範囲)を
        /// 超える・数として読めないときは false。8〜32 ビットの幅の検査は呼び出し側(<see cref="ZnTypeRef.TryGetIntegerRange"/>)。
        /// </summary>
        public static bool TryParse(string? text, IntegerType type, out long value)
        {
            value = 0;
            if (string.IsNullOrWhiteSpace(text))
            {
                return false;
            }
            // decimal は 28〜29 桁まで正確なので、64 ビットの整数を丸めずに読める(指数・小数点の表記も受ける)。
            if (!decimal.TryParse(text, NumberStyles.Float, CultureInfo.InvariantCulture, out decimal number)
                || number != decimal.Truncate(number))
            {
                return false;
            }
            if (type == IntegerType.UInt64)
            {
                if (number < 0 || number > ulong.MaxValue)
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
    }
}
