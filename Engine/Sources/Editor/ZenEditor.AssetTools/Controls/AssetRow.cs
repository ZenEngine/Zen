using Avalonia;
using Avalonia.Controls;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.AssetTools.Controls
{
    /// <summary>
    /// アセットの<b>行表示</b>の見た目(エディタで 1 つ): 左に画像(サムネ/グリフ + 型バー)、1 行目に名前、
    /// 2 行目に薄字で型と場所。コンテンツブラウザのリスト表示と、詳細パネルのアセットピッカー
    /// (<see cref="AssetListView"/> の行表示)が同じこれを使う = どこで見ても同じ行。
    /// 中身(画像の出し方・名前のハイライトやその場編集)は置き場ごとに違うので、<see cref="Icon"/> と
    /// <see cref="Title"/> は差し込み口にし、並び・寸法・文字の強弱はここで決める。
    /// </summary>
    public sealed class AssetRow : Grid
    {
        public static readonly StyledProperty<object?> IconProperty =
            AvaloniaProperty.Register<AssetRow, object?>(nameof(Icon));

        public static readonly StyledProperty<object?> TitleProperty =
            AvaloniaProperty.Register<AssetRow, object?>(nameof(Title));

        public static readonly StyledProperty<string?> SubtitleProperty =
            AvaloniaProperty.Register<AssetRow, string?>(nameof(Subtitle));

        public static readonly StyledProperty<double> IconSizeProperty =
            AvaloniaProperty.Register<AssetRow, double>(nameof(IconSize), DefaultIconSize);

        /// <summary>行の標準の画像寸法(px)。2 行ぶんの高さに合わせる。</summary>
        public const double DefaultIconSize = 32;

        private readonly ContentControl _icon;
        private readonly ContentControl _title;
        private readonly TextBlock _subtitle;

        public AssetRow()
        {
            ColumnDefinitions = new ColumnDefinitions("Auto,*");
            Margin = new Thickness(0, 2);
            _icon = new ContentControl
            {
                Width = DefaultIconSize,
                Height = DefaultIconSize,
                Margin = new Thickness(0, 0, 8, 0),
                VerticalAlignment = VerticalAlignment.Center,
                HorizontalContentAlignment = HorizontalAlignment.Center,
                VerticalContentAlignment = VerticalAlignment.Center,
            };
            _title = new ContentControl { VerticalAlignment = VerticalAlignment.Center };
            _subtitle = new TextBlock
            {
                FontSize = 11,
                Opacity = 0.6,
                TextTrimming = TextTrimming.CharacterEllipsis,
                IsVisible = false,
            };
            var text = new StackPanel { VerticalAlignment = VerticalAlignment.Center, Spacing = 1 };
            text.Children.Add(_title);
            text.Children.Add(_subtitle);
            SetColumn(text, 1);
            Children.Add(_icon);
            Children.Add(text);
        }

        /// <summary>左の画像(通常は <see cref="AssetThumbnail"/>)。null = 画像の列ごと詰める。</summary>
        public object? Icon { get => GetValue(IconProperty); set => SetValue(IconProperty, value); }

        /// <summary>1 行目(名前。文字列か、ハイライト/その場編集のコントロール)。</summary>
        public object? Title { get => GetValue(TitleProperty); set => SetValue(TitleProperty, value); }

        /// <summary>2 行目の薄字(型 · 場所)。空なら 1 行。</summary>
        public string? Subtitle { get => GetValue(SubtitleProperty); set => SetValue(SubtitleProperty, value); }

        /// <summary>画像の大きさ(px。既定 <see cref="DefaultIconSize"/>)。</summary>
        public double IconSize { get => GetValue(IconSizeProperty); set => SetValue(IconSizeProperty, value); }

        /// <summary>行の 2 行目の文面(型 · 場所)。置き場によらず同じ書式にする。</summary>
        public static string FormatSubtitle(string? typeName, string? location)
        {
            bool hasType = !string.IsNullOrEmpty(typeName);
            bool hasLocation = !string.IsNullOrEmpty(location);
            return hasType && hasLocation ? $"{typeName}  ·  {location}" : hasType ? typeName! : location ?? string.Empty;
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == IconProperty)
            {
                _icon.Content = change.NewValue;
                _icon.IsVisible = change.NewValue != null;
            }
            else if (change.Property == TitleProperty)
            {
                _title.Content = change.NewValue is string s
                    ? new TextBlock { Text = s, TextTrimming = TextTrimming.CharacterEllipsis }
                    : change.NewValue;
            }
            else if (change.Property == IconSizeProperty)
            {
                _icon.Width = IconSize;
                _icon.Height = IconSize;
            }
            else if (change.Property == SubtitleProperty)
            {
                _subtitle.Text = change.NewValue as string;
                _subtitle.IsVisible = !string.IsNullOrEmpty(_subtitle.Text);
            }
        }
    }
}
