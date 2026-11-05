using System;
using System.Globalization;
using Avalonia;
using Avalonia.Input;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 小数(double)の数値入力。直接編集では四則演算と括弧を受ける(<see cref="NumericExpression"/>)。
    /// 整数の値は <see cref="IntegerBox"/> / <see cref="UnsignedIntegerBox"/> を使う。
    /// </summary>
    public class FloatBox : NumericBox<double>
    {
        /// <summary>既定の書式: 小数は最低 1 桁・末尾の 0 は省く(1.0 / 2.3 / 0.6667)。</summary>
        public const string DefaultFormat = "0.0###";

        static FloatBox()
        {
            FormatStringProperty.OverrideDefaultValue<FloatBox>(DefaultFormat);
        }

        public FloatBox()
        {
            OnValueOrFormatChanged();
        }

        protected override bool TryParse(string text, out double value)
        {
            double? result = NumericExpression.Evaluate(text);
            value = result ?? 0.0;
            return result.HasValue;
        }

        protected override string Format(double value) => value.ToString(FormatString, CultureInfo.InvariantCulture);

        protected override double Offset(double start, double offset, KeyModifiers modifiers) => start + offset;

        protected override double StepFrom(double basis, int direction, double multiplier) => basis + (direction * Step * multiplier);
    }
}
