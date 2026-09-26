using System;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Markup.Xaml.Styling;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>検索ボックスのクリア(×)ボタン: 文字がある間だけ出て、押すと中身を消し、フォーカスは欄に残る。</summary>
    public sealed class SearchBoxTests
    {
        private static (TextBox Box, Window Window) Show(TextBox box)
        {
            var window = new Window { Content = new StackPanel { Children = { box } }, Width = 300, Height = 100 };
            window.Show();
            window.UpdateLayout();
            return (box, window);
        }

        [AvaloniaFact]
        public void ClearButton_ShowsOnlyWithText_AndClearsKeepingFocus()
        {
            var box = new TextBox { Width = 200 };
            SearchBox.SetIsClearable(box, true);
            (_, Window window) = Show(box);
            Button clear = Assert.IsType<Button>(box.InnerRightContent);
            Assert.Contains(SearchBox.ClearButtonClass, clear.Classes);
            Assert.False(clear.IsVisible);
            Assert.False(clear.Focusable);

            box.Focus();
            window.KeyTextInput("grid");
            Assert.Equal("grid", box.Text);
            Assert.True(clear.IsVisible);

            window.UpdateLayout();
            Point center = clear.TranslatePoint(new Point(clear.Bounds.Width / 2, clear.Bounds.Height / 2), window)!.Value;
            window.MouseDown(center, MouseButton.Left);
            window.MouseUp(center, MouseButton.Left);

            Assert.True(string.IsNullOrEmpty(box.Text));
            Assert.False(clear.IsVisible);
            Assert.True(box.IsFocused); // そのまま打ち直せる
        }

        [AvaloniaFact]
        public void TurningItOff_RemovesOnlyOurButton_AndExistingInnerContentIsLeftAlone()
        {
            var box = new TextBox();
            SearchBox.SetIsClearable(box, true);
            Assert.NotNull(box.InnerRightContent);
            SearchBox.SetIsClearable(box, false);
            Assert.Null(box.InnerRightContent);

            var custom = new TextBlock { Text = "px" };
            var withUnit = new TextBox { InnerRightContent = custom };
            SearchBox.SetIsClearable(withUnit, true);
            Assert.Same(custom, withUnit.InnerRightContent);
        }

        [AvaloniaFact]
        public void EditorTheme_SearchClass_TurnsItOn()
        {
            // 検索欄は Classes="search" を付けるだけで × が付く(エディタ本体のテーマが有効にする)。
            var theme = new StyleInclude(new Uri("avares://ZenEditor.UITests/"))
            {
                Source = new Uri("avares://ZenEditor.App/Themes/ZenDarkTheme.axaml"),
            };
            Application.Current!.Styles.Add(theme);
            try
            {
                var search = new TextBox();
                search.Classes.Add("search");
                var plain = new TextBox();
                var window = new Window { Content = new StackPanel { Children = { search, plain } } };
                window.Show();
                window.UpdateLayout();

                Assert.True(SearchBox.GetIsClearable(search));
                Assert.IsType<Button>(search.InnerRightContent);
                Assert.False(SearchBox.GetIsClearable(plain)); // 普通の入力欄には付けない
                Assert.Null(plain.InnerRightContent);
            }
            finally
            {
                Application.Current.Styles.Remove(theme);
            }
        }
    }
}
