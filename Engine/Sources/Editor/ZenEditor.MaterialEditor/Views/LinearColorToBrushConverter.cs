using System;
using System.Globalization;
using Avalonia.Data.Converters;
using Avalonia.Media;
using LinearColor = ZenEditor.Mathematics.LinearColor;
using MathColor = ZenEditor.Mathematics.Color;

namespace ZenEditor.MaterialEditor.Views
{
    /// <summary>線形カラー(<see cref="LinearColor"/>)を sRGB の <see cref="IBrush"/> へ変換する(コメント枠の色など)。</summary>
    public sealed class LinearColorToBrushConverter : IValueConverter
    {
        public static readonly LinearColorToBrushConverter Instance = new();

        public object? Convert(object? value, Type targetType, object? parameter, CultureInfo culture)
        {
            if (value is LinearColor lc)
            {
                MathColor c = lc.ToSrgb();
                return new SolidColorBrush(Color.FromArgb(c.A, c.R, c.G, c.B));
            }
            return Brushes.Transparent;
        }

        public object? ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            throw new NotSupportedException();
    }
}
