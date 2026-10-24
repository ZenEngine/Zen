using System;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.App.Input;
using ZenEditor.Controls;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.SceneOutliner.Views;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>
    /// パネルのショートカット(Outliner の F2 等)が、フォーカスが「どこにも無い」状態になった後も効くこと。
    /// 実際に起きていた経路: リネーム欄を Enter で閉じる(フォーカスを持ったまま非表示 → フォーカスは null)/
    /// フォーカスしていた行が構造変更で消える。どちらも次のキーが Window に届き、コマンドの Source が null になっていた。
    /// </summary>
    public class InputFocusRecoveryTests
    {
        private sealed class PanelVm
        {
        }

        private static (Window Window, StackPanel Panel, PanelVm Vm, Func<int> Fired) Mount()
        {
            var commands = new CommandRegistry();
            var keymap = new Keymap();
            int fired = 0;
            var vm = new PanelVm();
            commands.Register(new CommandDescriptor
            {
                Id = "Test.Rename",
                Title = "Rename",
                // Outliner.Rename と同じ: 宛先のパネルの VM が Source に載っていないと実行できない。
                CanExecute = ctx => ctx.Source is PanelVm,
                Execute = _ => fired++,
            });
            keymap.Add(new ZenEditor.UI.KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F2"),
                CommandId = "Test.Rename",
                When = ctx => ctx.Keys.GetString(InputScope.FocusedPanelKey) == "Outliner",
            });

            var panel = new StackPanel { DataContext = vm };
            InputScope.SetName(panel, "Outliner");
            var window = new Window { Content = panel, Width = 300, Height = 200 };
            _ = new InputManager(window, commands, keymap, new ContextKeyService(), new SelectionService(), new AvaloniaClipboard(() => null));
            window.Show();
            return (window, panel, vm, () => fired);
        }

        [AvaloniaFact]
        public void ShortcutStillReachesThePanel_AfterTheFocusedElementDisappears()
        {
            (Window w, StackPanel panel, _, Func<int> fired) = Mount();
            var row = new Button { Content = "row" };
            panel.Children.Add(row);
            w.UpdateLayout();
            row.Focus();
            w.KeyPressQwerty(PhysicalKey.F2, RawInputModifiers.None);
            Assert.Equal(1, fired());

            // 行が消える(構造変更で回収された相当)→ フォーカスは null。
            panel.Children.Remove(row);
            w.UpdateLayout();
            Assert.Null(w.FocusManager!.GetFocusedElement());
            w.KeyPressQwerty(PhysicalKey.F2, RawInputModifiers.None);
            Assert.Equal(2, fired());
        }

        [AvaloniaFact]
        public void ShortcutDoesNotReachAPanelThatIsNoLongerShown()
        {
            (Window w, StackPanel panel, _, Func<int> fired) = Mount();
            var row = new Button { Content = "row" };
            panel.Children.Add(row);
            w.UpdateLayout();
            row.Focus();

            row.IsVisible = false;   // フォーカスは null へ(可視でなくなった要素はフォーカスを手放す)
            panel.IsVisible = false; // パネルごと閉じた = 宛先にしない
            w.UpdateLayout();
            Assert.Null(w.FocusManager!.GetFocusedElement());
            w.KeyPressQwerty(PhysicalKey.F2, RawInputModifiers.None);
            Assert.Equal(0, fired());
        }

        [AvaloniaFact]
        public void InlineEditor_ClosingWithEnter_ReturnsFocusToTheCell()
        {
            (Window w, StackPanel panel, _, Func<int> fired) = Mount();
            // 一覧のセル相当(フォーカス可能)の中に編集欄。
            var editor = new InlineEditTextBox { Text = "Name" };
            var cell = new Border { Focusable = true, Child = editor };
            panel.Children.Add(cell);
            editor.Committed += (_, _) => editor.IsVisible = false; // 確定で編集欄を閉じる(Outliner の IsEditing=false 相当)
            w.UpdateLayout();
            editor.Focus();
            Assert.True(editor.IsFocused);

            w.KeyPressQwerty(PhysicalKey.Enter, RawInputModifiers.None);
            Assert.False(editor.IsVisible);
            Assert.Same(cell, w.FocusManager!.GetFocusedElement()); // null へ落ちない

            // 続けての F2 がパネルに届く。
            w.KeyPressQwerty(PhysicalKey.F2, RawInputModifiers.None);
            Assert.Equal(1, fired());
        }

        [AvaloniaFact]
        public void ShortcutDoesNotReachADisabledPanel()
        {
            (Window w, StackPanel panel, _, Func<int> fired) = Mount();
            var row = new Button { Content = "row" };
            panel.Children.Add(row);
            w.UpdateLayout();
            row.Focus();

            panel.IsEnabled = false; // 無効化でフォーカスは外れる。無効なパネルへは届けない
            w.UpdateLayout();
            Assert.Null(w.FocusManager!.GetFocusedElement());
            w.KeyPressQwerty(PhysicalKey.F2, RawInputModifiers.None);
            Assert.Equal(0, fired());
        }

        // ---- Outliner の行(実際の行 VM とセル)----

        [AvaloniaFact]
        public void BeginRename_WhileEditing_KeepsTypedText()
        {
            var item = new LevelTreeItemViewModel(new LevelAsset { Name = "Level" });
            item.BeginRename();
            item.EditingName = "typed";
            item.BeginRename(); // 編集中にもう一度 F2
            Assert.True(item.IsEditing);
            Assert.Equal("typed", item.EditingName); // 入力中の文字を捨てない
            Assert.Equal("Level", item.DisplayName);
        }

        [AvaloniaFact]
        public void BeginRename_WhileEditing_ReshowsTheEditorFocusedAndSelected()
        {
            var item = new LevelTreeItemViewModel(new LevelAsset { Name = "Level" });
            var cell = new OutlinerItemCell { DataContext = item };
            var window = new Window { Content = cell, Width = 300, Height = 100 };
            window.Show();
            item.BeginRename();
            window.UpdateLayout();
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();
            InlineEditTextBox editor = cell.FindControl<InlineEditTextBox>("Editor")!;
            Assert.True(editor.IsFocused);

            // 入力を足してキャレットを末尾へ(選択なし)。ここで F2 をもう一度。
            item.EditingName = "Level2";
            window.UpdateLayout();
            editor.SelectionStart = editor.SelectionEnd = editor.Text!.Length;
            item.BeginRename();
            window.UpdateLayout();
            Avalonia.Threading.Dispatcher.UIThread.RunJobs();

            // 編集欄を出し直す = フォーカスを取り直して全選択(入力は保つ)。
            Assert.True(item.IsEditing);
            Assert.Equal("Level2", editor.Text);
            Assert.True(editor.IsFocused);
            Assert.Equal(0, editor.SelectionStart);
            Assert.Equal(editor.Text.Length, editor.SelectionEnd);
        }

        [AvaloniaFact]
        public void OutlinerCell_RecycledToAnotherRow_CancelsThePreviousRowsEdit()
        {
            var first = new LevelTreeItemViewModel(new LevelAsset { Name = "First" });
            var second = new LevelTreeItemViewModel(new LevelAsset { Name = "Second" });
            var cell = new OutlinerItemCell { DataContext = first };
            var window = new Window { Content = cell, Width = 300, Height = 100 };
            window.Show();
            window.UpdateLayout();

            first.BeginRename();
            first.EditingName = "Renamed";
            window.UpdateLayout();

            // 行の再利用: 編集中のセルが別の行へ付け替わる。
            cell.DataContext = second;
            window.UpdateLayout();
            Assert.False(first.IsEditing);          // 前の行は編集が閉じる(F2 で再び編集できる)
            Assert.Equal("First", first.DisplayName); // 取り消し = 確定しない
            Assert.False(second.IsEditing);
            Assert.Equal("Second", second.DisplayName); // 新しい行へ誤って確定しない

            first.BeginRename();
            Assert.True(first.IsEditing);
            Assert.Equal("First", first.EditingName);
        }
    }
}
