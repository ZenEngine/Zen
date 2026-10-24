using System;
using System.Globalization;
using Avalonia.Data.Converters;
using Avalonia.Media;
using ZenEditor.Core.Services;

namespace ZenEditor.App.Views
{
    /// <summary>LogLevel → 文字色。UE の Output Log のような重大度別カラーリング。</summary>
    public sealed class LogLevelBrushConverter : IValueConverter
    {
        public static readonly LogLevelBrushConverter Instance = new();

        private static readonly IBrush Trace = new SolidColorBrush(Color.FromRgb(0x80, 0x86, 0x8C));
        private static readonly IBrush Debug = new SolidColorBrush(Color.FromRgb(0x9A, 0xA1, 0xA7));
        private static readonly IBrush Info = new SolidColorBrush(Color.FromRgb(0xD8, 0xDC, 0xE0));
        private static readonly IBrush Warning = new SolidColorBrush(Color.FromRgb(0xE6, 0xB4, 0x50));
        private static readonly IBrush Error = new SolidColorBrush(Color.FromRgb(0xE5, 0x70, 0x5A));
        private static readonly IBrush Fatal = new SolidColorBrush(Color.FromRgb(0xFF, 0x3B, 0x30));

        public object Convert(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            value switch
            {
                LogLevel.Trace => Trace,
                LogLevel.Debug => Debug,
                LogLevel.Warning => Warning,
                LogLevel.Error => Error,
                LogLevel.Fatal => Fatal,
                _ => Info,
            };

        public object ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            throw new NotSupportedException();
    }
}
