using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Avalonia.Threading;
using Avalonia.VisualTree;
using Xunit;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>SearchPalette(検索ボックス+リスト+キーボードナビ)の基本操作のヘッドレステスト。</summary>
    public sealed class SearchPaletteTests
    {
        private static SearchPaletteItem Item(string name, List<string> executed) =>
            new() { DisplayName = name, Execute = () => executed.Add(name) };

        private static (Window Window, SearchPalette Palette, TextBox Box, List<string> Executed) Open(
            params string[] names)
        {
            var executed = new List<string>();
            var palette = new SearchPalette(names.Select(n => Item(n, executed)).ToList());
            var window = new Window { Width = 400, Height = 400, Content = palette };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            TextBox box = palette.GetVisualDescendants().OfType<TextBox>().Single();
            return (window, palette, box, executed);
        }

        private static void PressKey(InputElement target, Key key) =>
            target.RaiseEvent(new KeyEventArgs
            {
                RoutedEvent = InputElement.KeyDownEvent,
                Key = key,
                Source = target,
            });

        [AvaloniaFact]
        public void TypeToFilter_ThenEnter_ExecutesSingleMatch_AndRequestsClose()
        {
            var (window, palette, box, executed) = Open("Add", "Multiply", "Divide");
            int closed = 0;
            palette.CloseRequested += () => closed++;

            box.Text = "mul";
            Dispatcher.UIThread.RunJobs();

            Assert.Equal(new[] { "Multiply" }, palette.VisibleItems.Select(i => i.DisplayName));

            PressKey(box, Key.Enter);

            Assert.Equal(new[] { "Multiply" }, executed);
            Assert.Equal(1, closed);
            window.Close();
        }

        [AvaloniaFact]
        public void ArrowKeys_MoveSelection_EnterExecutesSelected()
        {
            var (window, palette, box, executed) = Open("Add", "Multiply", "Divide");

            // 初期選択は先頭。↓↓で 3 番目、↑で 2 番目へ。
            PressKey(box, Key.Down);
            PressKey(box, Key.Down);
            PressKey(box, Key.Up);
            PressKey(box, Key.Enter);

            Assert.Equal(new[] { "Multiply" }, executed);
            window.Close();
        }

        [AvaloniaFact]
        public void Escape_RequestsClose_WithoutExecuting()
        {
            var (window, palette, box, executed) = Open("Add", "Multiply");
            int closed = 0;
            palette.CloseRequested += () => closed++;

            PressKey(box, Key.Escape);

            Assert.Empty(executed);
            Assert.Equal(1, closed);
            window.Close();
        }

        [AvaloniaFact]
        public void NoMatch_Enter_DoesNothing()
        {
            var (window, palette, box, executed) = Open("Add");
            box.Text = "zzz";
            Dispatcher.UIThread.RunJobs();

            Assert.Empty(palette.VisibleItems);
            PressKey(box, Key.Enter);

            Assert.Empty(executed);
            window.Close();
        }

        // ===== チェックモード(multi-select・stay-open)=====

        private static SearchPaletteItem CheckItem(string name, Dictionary<string, bool> state) =>
            new()
            {
                DisplayName = name,
                GetIsChecked = () => state[name],
                SetIsChecked = v => state[name] = v,
            };

        private static (Window Window, SearchPalette Palette, TextBox Box, Dictionary<string, bool> State)
            OpenCheckable(SearchPaletteOptions? options, params string[] names)
        {
            var state = names.ToDictionary(n => n, _ => false);
            var palette = new SearchPalette(names.Select(n => CheckItem(n, state)).ToList(), options);
            var window = new Window { Width = 400, Height = 400, Content = palette };
            window.Show();
            Dispatcher.UIThread.RunJobs();
            window.Measure(new Avalonia.Size(400, 400));
            window.Arrange(new Avalonia.Rect(0, 0, 400, 400));
            Dispatcher.UIThread.RunJobs();
            TextBox box = palette.GetVisualDescendants().OfType<TextBox>().Single();
            return (window, palette, box, state);
        }

        [AvaloniaFact]
        public void CheckMode_Enter_Toggles_AndStaysOpen()
        {
            var (window, palette, box, state) = OpenCheckable(null, "Mesh", "Texture");
            int closed = 0;
            palette.CloseRequested += () => closed++;

            PressKey(box, Key.Enter); // 先頭 "Mesh" をトグル(ON)
            Assert.True(state["Mesh"]);
            Assert.Equal(0, closed); // stay-open

            PressKey(box, Key.Enter); // 再トグル(OFF)
            Assert.False(state["Mesh"]);
            Assert.Equal(0, closed);

            // チェック表示(行内 CheckBox)も実体と同期している。
            var check = palette.GetVisualDescendants().OfType<CheckBox>().First();
            Assert.False(check.IsChecked);
            window.Close();
        }

        [AvaloniaFact]
        public void CheckMode_SearchFilter_TogglesOnlyMatch()
        {
            var (window, palette, box, state) = OpenCheckable(null, "Mesh", "Material", "Texture");

            box.Text = "tex";
            Dispatcher.UIThread.RunJobs();
            Assert.Equal(new[] { "Texture" }, palette.VisibleItems.Select(i => i.DisplayName));

            PressKey(box, Key.Enter);
            Assert.True(state["Texture"]);
            Assert.False(state["Mesh"]);
            Assert.False(state["Material"]);
            window.Close();
        }

        [AvaloniaFact]
        public void CheckMode_Escape_StillCloses()
        {
            var (window, palette, box, _) = OpenCheckable(null, "Mesh");
            int closed = 0;
            palette.CloseRequested += () => closed++;

            PressKey(box, Key.Escape);
            Assert.Equal(1, closed);
            window.Close();
        }

        // ===== 検索欄の閾値モード =====

        [AvaloniaFact]
        public void SearchThreshold_HidesBox_UntilExceeded()
        {
            var few = new SearchPaletteOptions { SearchThreshold = 20 };
            var (w1, p1, _, _) = OpenCheckable(few, Enumerable.Range(0, 20).Select(i => $"T{i}").ToArray());
            Assert.False(p1.IsSearchBoxVisible); // ちょうど閾値 = 出さない
            w1.Close();

            var (w2, p2, _, _) = OpenCheckable(few, Enumerable.Range(0, 21).Select(i => $"T{i}").ToArray());
            Assert.True(p2.IsSearchBoxVisible); // 超過 = 出す
            w2.Close();

            // 既定(オプションなし)は常時表示。
            var (w3, p3, _, _) = OpenCheckable(null, "A", "B");
            Assert.True(p3.IsSearchBoxVisible);
            w3.Close();
        }

        // ===== フッタアクション(Clear 等)=====

        [AvaloniaFact]
        public void FooterAction_Executes_AndRefreshesCheckDisplay()
        {
            Dictionary<string, bool>? stateRef = null;
            var options = new SearchPaletteOptions
            {
                FooterActions = new[]
                {
                    new SearchPaletteAction
                    {
                        Label = "Clear",
                        Execute = () =>
                        {
                            foreach (string key in stateRef!.Keys.ToList())
                            {
                                stateRef[key] = false; // 外側(VM 相当)からの一括変更
                            }
                        },
                    },
                },
            };
            var (window, palette, box, state) = OpenCheckable(options, "Mesh", "Texture");
            stateRef = state;

            PressKey(box, Key.Enter); // "Mesh" を ON
            Assert.True(state["Mesh"]);

            Button clear = palette.GetVisualDescendants().OfType<Button>()
                .Single(b => b.Content as string == "Clear");
            clear.RaiseEvent(new Avalonia.Interactivity.RoutedEventArgs(Button.ClickEvent));
            Dispatcher.UIThread.RunJobs();

            Assert.False(state["Mesh"]); // アクション実行
            // チェック表示も再読込されて OFF に戻っている。
            Assert.All(
                palette.GetVisualDescendants().OfType<CheckBox>(),
                c => Assert.False(c.IsChecked));
            window.Close();
        }
    }
}
