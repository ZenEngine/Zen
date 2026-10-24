using System;
using System.Globalization;
using Avalonia.Data.Converters;
using Avalonia.Media;
using ZenEditor.Core.Services;

namespace ZenEditor.App.Views
{
    /// <summary>ToastSeverity → アクセント色(トーストの左ストライプ/リンク色)。</summary>
    public sealed class ToastSeverityBrushConverter : IValueConverter
    {
        public static readonly ToastSeverityBrushConverter Instance = new();

        private static readonly IBrush Info = new SolidColorBrush(Color.FromRgb(0x4C, 0x9A, 0xFF));
        private static readonly IBrush Success = new SolidColorBrush(Color.FromRgb(0x6F, 0xCF, 0x7F));
        private static readonly IBrush Warning = new SolidColorBrush(Color.FromRgb(0xE6, 0xB4, 0x50));
        private static readonly IBrush Error = new SolidColorBrush(Color.FromRgb(0xE5, 0x70, 0x5A));

        public object Convert(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            value switch
            {
                ToastSeverity.Success => Success,
                ToastSeverity.Warning => Warning,
                ToastSeverity.Error => Error,
                _ => Info,
            };

        public object ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            throw new NotSupportedException();
    }
}
