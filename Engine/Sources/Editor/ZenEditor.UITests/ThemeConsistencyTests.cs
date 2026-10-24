using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.Primitives;
using Avalonia.Headless.XUnit;
using Avalonia.Markup.Xaml.Styling;
using Avalonia.Media;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>
    /// エディタのテーマの基準(文字サイズ・文字色・メニューの面)が**表示先に依らず**揃っていること。
    /// 窓の中と、窓の外に出るポップアップ(メニューバーのドロップダウン・右クリック・ドロップダウン・フライアウト・
    /// コンボボックスの一覧・ツールチップ)で同じ値になる。新しい種類のポップアップを使い始めたらここに足す。
    /// (以前は Window の Setter だけで基準を決めていて、ポップアップが Fluent 既定の 14 / 真っ白に戻っていた。)
    /// </summary>
    public sealed class ThemeConsistencyTests
    {
        private const double BaseFontSize = 12;
        private static readonly Color ZenText = Color.Parse("#D8DCE0");
        private static readonly Color ZenMenuBackground = Color.Parse("#2C3033");

        private static IDisposable LoadEditorTheme()
        {
            var theme = new StyleInclude(new Uri("avares://ZenEditor.UITests/"))
            {
                Source = new Uri("avares://ZenEditor.App/Themes/ZenDarkTheme.axaml"),
            };
            Application.Current!.Styles.Add(theme);
            return new Restore(() => Application.Current.Styles.Remove(theme));
        }

        private sealed class Restore(Action undo) : IDisposable
        {
            public void Dispose() => undo();
        }

        /// <summary>窓とそのオーバーレイ(ヘッドレスのポップアップ置き場)から、指定文字の TextBlock を探す。</summary>
        private static TextBlock Text(Window window, string text)
        {
            IEnumerable<Visual> roots = new Visual[] { window }
                .Concat(OverlayLayer.GetOverlayLayer(window)?.GetVisualDescendants() ?? Enumerable.Empty<Visual>());
            return roots.SelectMany(r => r.GetVisualDescendants().Prepend(r)).OfType<TextBlock>()
                .First(t => t.Text == text);
        }

        private static void AssertBase(TextBlock text, string where)
        {
            Assert.True(text.FontSize == BaseFontSize, $"{where}: 文字サイズ {text.FontSize}(基準 {BaseFontSize})");
            Color? color = (text.Foreground as ISolidColorBrush)?.Color;
            Assert.True(color == ZenText, $"{where}: 文字色 {color}(基準 {ZenText})");
        }

        [AvaloniaFact]
        public void EveryPopupKind_UsesTheBaseFontSizeAndTextColor()
        {
            using IDisposable _ = LoadEditorTheme();

            var barItem = new MenuItem { Header = "File", ItemsSource = new List<Control> { new MenuItem { Header = "InMenuBar" } } };
            var menuBar = new Menu { ItemsSource = new List<Control> { barItem } };
            var contextTarget = new Border { Width = 20, Height = 20 };
            var dropDown = new DropDownButton { Content = "Mode", Flyout = new MenuFlyout { ItemsSource = new List<Control> { new MenuItem { Header = "InDropDown" } } } };
            var flyoutButton = new Button { Content = "Fly", Flyout = new Flyout { Content = new TextBlock { Text = "InFlyout" } } };
            var combo = new ComboBox { ItemsSource = new[] { "InComboA", "InComboB" }, SelectedIndex = 0 };
            var tipTarget = new Button { Content = "Tip" };
            ToolTip.SetTip(tipTarget, "InToolTip");
            var window = new Window
            {
                Width = 600,
                Height = 500,
                Content = new StackPanel
                {
                    Children = { menuBar, new TextBlock { Text = "InWindow" }, contextTarget, dropDown, flyoutButton, combo, tipTarget },
                },
            };
            window.Show();
            window.UpdateLayout();

            barItem.IsSubMenuOpen = true;
            var context = new ContextMenu
            {
                ItemsSource = new List<Control> { new MenuItem { Header = "InContextMenu" } },
                Placement = PlacementMode.BottomEdgeAlignedLeft,
                PlacementTarget = contextTarget,
            };
            context.Open(contextTarget);
            dropDown.Flyout!.ShowAt(dropDown);
            flyoutButton.Flyout!.ShowAt(flyoutButton);
            combo.IsDropDownOpen = true;
            ToolTip.SetIsOpen(tipTarget, true);
            Dispatcher.UIThread.RunJobs();

            AssertBase(Text(window, "InWindow"), "窓の中");
            AssertBase(Text(window, "InMenuBar"), "メニューバーのドロップダウン");
            AssertBase(Text(window, "InContextMenu"), "右クリックメニュー");
            AssertBase(Text(window, "InDropDown"), "ドロップダウンのメニュー");
            AssertBase(Text(window, "InFlyout"), "フライアウト");
            AssertBase(Text(window, "InComboB"), "コンボボックスの一覧");
            AssertBase(Text(window, "InToolTip"), "ツールチップ");

            // メニューの面(背景)も 1 つ: メニューバーのドロップダウンと右クリックが同じ色。
            Color? contextBackground = (context.Background as ISolidColorBrush)?.Color;
            Assert.Equal(ZenMenuBackground, contextBackground);
            Border barPopupBorder = OverlayLayer.GetOverlayLayer(window)!.GetVisualDescendants().OfType<Border>()
                .First(b => b.GetVisualDescendants().OfType<TextBlock>().Any(t => t.Text == "InMenuBar") && b.Background is ISolidColorBrush);
            Assert.Equal(ZenMenuBackground, ((ISolidColorBrush)barPopupBorder.Background!).Color);
        }

        [AvaloniaFact]
        public void CheckMenuItems_DrawTheCheckBoxLook_ShownEvenWhenUnchecked_RadioKeepsTheDot()
        {
            // メニューのチェックの印 = CheckBox と同じ見た目(Theme Gallery と同じ): 色は CheckBox のテーマリソースから引く。
            using IDisposable _ = LoadEditorTheme();
            var on = new MenuItem { Header = "On", ToggleType = MenuItemToggleType.CheckBox, IsChecked = true };
            var off = new MenuItem { Header = "Off", ToggleType = MenuItemToggleType.CheckBox, IsChecked = false };
            var radio = new MenuItem { Header = "Radio", ToggleType = MenuItemToggleType.Radio, IsChecked = true };
            var reference = new CheckBox { IsChecked = true };
            var target = new Border { Width = 20, Height = 20 };
            var window = new Window { Content = new StackPanel { Children = { target, reference } }, Width = 400, Height = 300 };
            window.Show();
            var menu = new ContextMenu { ItemsSource = new List<Control> { on, off, radio }, PlacementTarget = target };
            menu.Open(target);
            Dispatcher.UIThread.RunJobs();

            static ContentControl Toggle(MenuItem item) =>
                item.GetVisualDescendants().OfType<ContentControl>().First(c => c.Name == "PART_ToggleIconPresenter");
            static Border? Box(MenuItem item) => Toggle(item).GetVisualDescendants().OfType<Border>().FirstOrDefault(b => b.Classes.Contains("menuCheck"));
            static bool TickVisible(MenuItem item) =>
                Toggle(item).GetVisualDescendants().OfType<Avalonia.Controls.Shapes.Path>().Any(p => p.IsEffectivelyVisible);

            Assert.True(Toggle(off).IsEffectivelyVisible); // 外れていても箱は出る = 切り替えられる項目だと分かる
            Assert.NotNull(Box(off));
            Assert.True(Box(off)!.Bounds.Width > 0);       // 描かれる大きさがある(0 サイズで消えない)
            Assert.False(TickVisible(off));
            Assert.True(TickVisible(on));

            // チェック時の塗り = 本物の CheckBox のチェック時の塗り(同じテーマリソース)。
            Border referenceBox = reference.GetVisualDescendants().OfType<Border>().First(b => b.Name == "NormalRectangle");
            Assert.Equal(((ISolidColorBrush)referenceBox.Background!).Color, ((ISolidColorBrush)Box(on)!.Background!).Color);
            Assert.Null(Box(radio));                          // ラジオは●のまま
            menu.Close();
        }
    }
}
