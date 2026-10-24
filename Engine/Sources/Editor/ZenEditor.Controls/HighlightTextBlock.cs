using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Documents;
using Avalonia.Media;

namespace ZenEditor.Controls
{
    /// <summary>
    /// 検索語に一致した部分文字列をハイライト表示する <see cref="TextBlock"/>。
    /// <see cref="TextBlock.Text"/> と <see cref="SearchText"/> を与えると、大文字小文字を
    /// 無視して一致箇所(全出現)を強調する。検索語が空のときは通常の Text 表示に戻る。
    /// 使い方: <c>ui:HighlightTextBlock Text="{Binding Name}" SearchText="{Binding ...}"</c>
    /// </summary>
    public class HighlightTextBlock : TextBlock
    {
        /// <summary>ハイライト対象の検索語。</summary>
        public static readonly StyledProperty<string?> SearchTextProperty =
            AvaloniaProperty.Register<HighlightTextBlock, string?>(nameof(SearchText));

        /// <summary>一致箇所の背景ブラシ。</summary>
        /// <summary>
        /// 一致部分の背景。既定はテーマキー <c>ZenControlsHighlightBrush</c>(ControlResources)を
        /// Template 優先度で結ぶので、ローカル指定/スタイルが常に勝つ。コード側で色は持たない。
        /// </summary>
        public static readonly StyledProperty<IBrush?> HighlightBrushProperty =
            AvaloniaProperty.Register<HighlightTextBlock, IBrush?>(nameof(HighlightBrush));

        /// <summary>一致箇所の文字色(未指定なら通常色のまま)。</summary>
        public static readonly StyledProperty<IBrush?> HighlightForegroundProperty =
            AvaloniaProperty.Register<HighlightTextBlock, IBrush?>(nameof(HighlightForeground));

        public HighlightTextBlock()
        {
            ControlResources.Ensure();
            Bind(HighlightBrushProperty, this.GetResourceObservable("ZenControlsHighlightBrush"),
                Avalonia.Data.BindingPriority.Template);
        }

        public string? SearchText
        {
            get => GetValue(SearchTextProperty);
            set => SetValue(SearchTextProperty, value);
        }

        public IBrush? HighlightBrush
        {
            get => GetValue(HighlightBrushProperty);
            set => SetValue(HighlightBrushProperty, value);
        }

        public IBrush? HighlightForeground
        {
            get => GetValue(HighlightForegroundProperty);
            set => SetValue(HighlightForegroundProperty, value);
        }

        protected override void OnPropertyChanged(AvaloniaPropertyChangedEventArgs change)
        {
            base.OnPropertyChanged(change);
            if (change.Property == TextProperty ||
                change.Property == SearchTextProperty ||
                change.Property == HighlightBrushProperty ||
                change.Property == HighlightForegroundProperty)
            {
                Rebuild();
            }
        }

        private void Rebuild()
        {
            string text = Text ?? string.Empty;
            string term = SearchText ?? string.Empty;

            // 一致処理不要: Inlines を空にして通常の Text 表示へフォールバックさせる。
            if (text.Length == 0 || string.IsNullOrEmpty(term))
            {
                Inlines?.Clear();
                return;
            }

            var inlines = new InlineCollection();
            int pos = 0;
            while (pos < text.Length)
            {
                int idx = text.IndexOf(term, pos, StringComparison.OrdinalIgnoreCase);
                if (idx < 0)
                {
                    inlines.Add(new Run(text.Substring(pos)));
                    break;
                }
                if (idx > pos)
                {
                    inlines.Add(new Run(text.Substring(pos, idx - pos)));
                }
                var hit = new Run(text.Substring(idx, term.Length))
                {
                    Background = HighlightBrush,
                };
                if (HighlightForeground != null)
                {
                    hit.Foreground = HighlightForeground;
                }
                inlines.Add(hit);
                pos = idx + term.Length;
            }

            Inlines = inlines;
        }
    }
}
