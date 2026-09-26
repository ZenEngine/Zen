using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Controls.Shapes;
using Avalonia.Controls.Templates;
using Avalonia.Layout;
using Avalonia.Media;

namespace ZenEditor.UI
{
    /// <summary>
    /// メニューのセクション見出し: 区切り線の位置にカテゴリ名を出す(「Edit ────」)。
    /// <see cref="Separator"/> の派生 = メニューが項目(MenuItem)として包まず、押せない・ホバーしない区切りのまま。
    /// 見た目はここで完結させる(Separator のテーマは型一致なので派生には当たらない)。
    /// </summary>
    public sealed class MenuSectionHeader : Separator
    {
        public static readonly StyledProperty<string> TitleProperty =
            AvaloniaProperty.Register<MenuSectionHeader, string>(nameof(Title), string.Empty);

        public MenuSectionHeader()
        {
            Focusable = false;
            IsHitTestVisible = false;
            Margin = new Thickness(0, 2, 0, 0);
            Template = new FuncControlTemplate<MenuSectionHeader>((header, _) =>
            {
                var text = new TextBlock
                {
                    FontSize = 11,
                    FontWeight = FontWeight.SemiBold,
                    Opacity = 0.55,
                    VerticalAlignment = VerticalAlignment.Center,
                    Margin = new Thickness(10, 3, 8, 3),
                    [!TextBlock.TextProperty] = header[!TitleProperty],
                };
                var line = new Rectangle
                {
                    Height = 1,
                    Opacity = 0.2,
                    VerticalAlignment = VerticalAlignment.Center,
                    Margin = new Thickness(0, 0, 8, 0),
                    [!Shape.FillProperty] = header[!TemplatedControl.ForegroundProperty],
                };
                var grid = new Grid { ColumnDefinitions = new ColumnDefinitions("Auto,*") };
                Grid.SetColumn(line, 1);
                grid.Children.Add(text);
                grid.Children.Add(line);
                return grid;
            });
        }

        public MenuSectionHeader(string title)
            : this()
        {
            Title = title;
        }

        /// <summary>見出しの文字(登録した表記のまま)。</summary>
        public string Title
        {
            get => GetValue(TitleProperty);
            set => SetValue(TitleProperty, value);
        }

        protected override Type StyleKeyOverride => typeof(MenuSectionHeader);
    }
}
