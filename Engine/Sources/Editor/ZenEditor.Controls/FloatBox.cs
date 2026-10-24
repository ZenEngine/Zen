using System;
using System.Globalization;
using Avalonia;
using Avalonia.Input;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 小数(double)の数値入力。直接編集では四則演算と括弧を受ける(<see cref="NumericExpression"/>)。
    /// <see cref="IsInteger"/> のときは確定値を整数へ丸め、既定の書式を "0" にする(整数の欄が専用の型へ移るまでの互換)。
    /// </summary>
    public class FloatBox : NumericBox<double>
    {
        /// <summary>既定の書式: 小数は最低 1 桁・末尾の 0 は省く(1.0 / 2.3 / 0.6667)。整数モードは "0"。</summary>
        public const string DefaultFormat = "0.0###";

        /// <summary>整数モード(確定値を丸め、既定書式 "0")。</summary>
        public static readonly StyledProperty<bool> IsIntegerProperty =
            AvaloniaProperty.Register<FloatBox, bool>(nameof(IsInteger));

        static FloatBox()
        {
            FormatStringProperty.OverrideDefaultValue<FloatBox>(DefaultFormat);
        }

        public FloatBox()
        {
            OnValueOrFormatChanged();
        }

        public bool IsInteger { get => GetValue(IsIntegerProperty); set => SetValue(IsIntegerProperty, value); }

        protected override bool TryParse(string text, out double value)
        {
            double? result = NumericExpression.Evaluate(text);
            value = result ?? 0.0;
            return result.HasValue;
        }

        protected override string Format(double value) =>
            value.ToString(IsInteger && FormatString == DefaultFormat ? "0" : FormatString, CultureInfo.InvariantCulture);

        protected override double Offset(double start, double offset, KeyModifiers modifiers)
        {
            double v = start + offset;
            if (IsInteger && modifiers.HasFlag(KeyModifiers.Control))
            {
                double snap = Math.Max(1, Math.Round(Step)); // 整数 + Ctrl = Step の倍数へ吸着
                v = Math.Round(v / snap) * snap;
            }
            return v;
        }

        protected override double StepFrom(double basis, int direction, double multiplier)
        {
            double step = Step * multiplier;
            if (IsInteger)
            {
                step = Math.Max(1, Math.Round(step));
            }
            return basis + (direction * step);
        }

        protected override double Clamp(double value) => base.Clamp(IsInteger ? Math.Round(value) : value);

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == IsIntegerProperty)
            {
                OnValueOrFormatChanged();
            }
        }
    }
}
