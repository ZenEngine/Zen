using System;
using System.Globalization;
using Avalonia.Data.Converters;
using Avalonia.Media;

namespace ZenEditor.App.Views
{
    /// <summary>
    /// ログのソース(Editor / Runtime / …)→ アイコングリフ(Segoe Fluent/MDL2)。
    /// Editor=編集ペン(0xE70F)、Runtime=再生(0xE768・実行中)。未知のソースはアイコンなし(ツールチップで文字表示)。
    /// PUA グリフはソースに直書きせず code point から生成する。
    /// </summary>
    public sealed class LogSourceGlyphConverter : IValueConverter
    {
        public static readonly LogSourceGlyphConverter Instance = new();

        public object Convert(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            (value as string) switch
            {
                "Editor" => ((char)0xE70F).ToString(),  // Edit(編集ペン)
                "Runtime" => ((char)0xE768).ToString(), // Play(実行中)
                _ => string.Empty,
            };

        public object ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            throw new NotSupportedException();
    }

    /// <summary>ログのソース → アイコン色。Editor=青・Runtime=緑・その他=灰。</summary>
    public sealed class LogSourceBrushConverter : IValueConverter
    {
        public static readonly LogSourceBrushConverter Instance = new();

        private static readonly IBrush Editor = new SolidColorBrush(Color.FromRgb(0x4C, 0x9A, 0xFF));
        private static readonly IBrush Runtime = new SolidColorBrush(Color.FromRgb(0x6F, 0xCF, 0x7F));
        private static readonly IBrush Other = new SolidColorBrush(Color.FromRgb(0x7D, 0x8B, 0x9A));

        public object Convert(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            (value as string) switch
            {
                "Editor" => Editor,
                "Runtime" => Runtime,
                _ => Other,
            };

        public object ConvertBack(object? value, Type targetType, object? parameter, CultureInfo culture) =>
            throw new NotSupportedException();
    }
}
