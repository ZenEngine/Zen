using System;
using Avalonia.Controls;
using Avalonia.Headless;
using Avalonia.Headless.XUnit;
using Avalonia.Input;
using Xunit;
using ZenEditor.App.Input;
using ZenEditor.Core.Services;
using ZenEditor.UI;

namespace ZenEditor.UITests
{
    /// <summary>単キーのショートカット(Details/Outliner の F/G/H 等)が TextBox の文字入力を食わない。</summary>
    public class InputManagerTextInputTests
    {
        private static (Window Window, TextBox Text, Button Other, Func<int> Fired) Mount()
        {
            var commands = new CommandRegistry();
            var keymap = new Keymap();
            int fired = 0;
            commands.Register(new CommandDescriptor { Id = "Test.G", Title = "G", Execute = _ => fired++ });
            keymap.Add(new ZenEditor.UI.KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "G"),
                CommandId = "Test.G",
                When = ctx => ctx.Keys.GetString(InputScope.FocusedPanelKey) == "Details",
            });

            var text = new TextBox();
            var other = new Button { Content = "x" };
            var panel = new StackPanel { Children = { text, other } };
            InputScope.SetName(panel, "Details");
            var window = new Window { Content = panel, Width = 300, Height = 200 };
            _ = new InputManager(window, commands, keymap, new ContextKeyService(), new SelectionService(), new AvaloniaClipboard(() => null));
            window.Show();
            window.UpdateLayout();
            return (window, text, other, () => fired);
        }

        [AvaloniaFact]
        public void TypingKey_InTextBox_IsNotRoutedToShortcut()
        {
            (Window w, TextBox text, _, Func<int> fired) = Mount();
            text.Focus();
            w.KeyPressQwerty(PhysicalKey.G, RawInputModifiers.None);
            w.KeyPressQwerty(PhysicalKey.G, RawInputModifiers.Shift);
            Assert.Equal(0, fired());
        }

        [AvaloniaFact]
        public void SameKey_OutsideTextBox_StillFiresShortcut()
        {
            (Window w, _, Button other, Func<int> fired) = Mount();
            other.Focus();
            w.KeyPressQwerty(PhysicalKey.G, RawInputModifiers.None);
            Assert.Equal(1, fired());
        }

        [Fact]
        public void IsTypingKey_ExcludesModifiedAndNonCharacterKeys()
        {
            Assert.True(InputManager.IsTypingKey(Key.G, KeyModifiers.None));
            Assert.True(InputManager.IsTypingKey(Key.G, KeyModifiers.Shift));
            Assert.True(InputManager.IsTypingKey(Key.D5, KeyModifiers.None));
            Assert.True(InputManager.IsTypingKey(Key.OemMinus, KeyModifiers.None));
            Assert.True(InputManager.IsTypingKey(Key.Space, KeyModifiers.None));
            Assert.False(InputManager.IsTypingKey(Key.G, KeyModifiers.Control));
            Assert.False(InputManager.IsTypingKey(Key.Z, KeyModifiers.Control | KeyModifiers.Shift));
            Assert.False(InputManager.IsTypingKey(Key.F2, KeyModifiers.None));
            Assert.False(InputManager.IsTypingKey(Key.Delete, KeyModifiers.None));
        }
    }
}
