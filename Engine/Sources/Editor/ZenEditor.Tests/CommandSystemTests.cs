using System.Collections.Generic;
using Xunit;
using ZenEditor.Extensibility;

namespace ZenEditor.Tests
{
    public class CommandSystemTests
    {
        private static CommandContext Ctx(IContextSnapshot? keys = null) =>
            new() { Services = null!, Keys = keys ?? ContextSnapshot.Empty };

        private static IContextSnapshot Keys(params (string, object?)[] pairs)
        {
            var dict = new Dictionary<string, object?>();
            foreach (var (k, v) in pairs)
            {
                dict[k] = v;
            }
            return new ContextSnapshot(dict);
        }

        // ---- KeyChord ----

        [Theory]
        [InlineData("Ctrl+S", ModKeys.Ctrl, "S")]
        [InlineData("ctrl+shift+P", ModKeys.Ctrl | ModKeys.Shift, "P")]
        [InlineData("F2", ModKeys.None, "F2")]
        public void KeyChord_ParsesAndRoundTrips(string text, ModKeys mods, string key)
        {
            Assert.True(KeyChord.TryParse(text, out KeyChord chord));
            Assert.Equal(new KeyChord(mods, key), chord);
            // ToString は正規化形（Ctrl→Shift→Alt→Meta→Key）で往復可能。
            Assert.True(KeyChord.TryParse(chord.ToString(), out KeyChord round));
            Assert.Equal(chord, round);
        }

        [Theory]
        [InlineData("")]
        [InlineData("Ctrl+")]
        [InlineData("Ctrl+S+P")]
        public void KeyChord_RejectsInvalid(string text) =>
            Assert.False(KeyChord.TryParse(text, out _));

        // ---- CommandRegistry ----

        [Fact]
        public void Registry_TryInvoke_RespectsCanExecute()
        {
            var reg = new CommandRegistry();
            int invoked = 0;
            reg.Register(new CommandDescriptor
            {
                Id = "x", Title = "X",
                CanExecute = c => c.Selection.Count > 0,
                Execute = _ => invoked++,
            });

            Assert.False(reg.TryInvoke("x", Ctx()));
            Assert.Equal(0, invoked);

            Assert.True(reg.TryInvoke("x", new CommandContext { Services = null!, Selection = new object[] { new() } }));
            Assert.Equal(1, invoked);
        }

        [Fact]
        public void Registry_Register_IsLastWins()
        {
            var reg = new CommandRegistry();
            reg.Register(new CommandDescriptor { Id = "x", Title = "First", Execute = _ => { } });
            reg.Register(new CommandDescriptor { Id = "x", Title = "Second", Execute = _ => { } });

            Assert.True(reg.TryGet("x", out CommandDescriptor cmd));
            Assert.Equal("Second", cmd.Title);
        }

        [Fact]
        public void Registry_TryInvoke_UnknownId_ReturnsFalse() =>
            Assert.False(new CommandRegistry().TryInvoke("nope", Ctx()));

        // ---- Keymap ----

        [Fact]
        public void Keymap_Resolve_PicksBindingForChord()
        {
            var km = new Keymap();
            km.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "Q"), CommandId = "File.Exit" });

            Assert.Equal("File.Exit", km.Resolve(new KeyChord(ModKeys.Ctrl, "Q"), Ctx()));
            Assert.Null(km.Resolve(new KeyChord(ModKeys.None, "Q"), Ctx()));
        }

        [Fact]
        public void Keymap_When_GatesByContext()
        {
            var km = new Keymap();
            km.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "Delete"),
                CommandId = "Outliner.Delete",
                When = c => c.Keys.GetString("focusedPanel") == "Outliner",
            });

            var chord = new KeyChord(ModKeys.None, "Delete");
            Assert.Null(km.Resolve(chord, Ctx(Keys(("focusedPanel", "ContentBrowser")))));
            Assert.Equal("Outliner.Delete", km.Resolve(chord, Ctx(Keys(("focusedPanel", "Outliner")))));
        }

        [Fact]
        public void Keymap_SameChord_DifferentWhen_RoutesToDifferentCommands()
        {
            var km = new Keymap();
            var del = new KeyChord(ModKeys.None, "Delete");
            km.Add(new KeyBinding { Chord = del, CommandId = "Outliner.Delete", When = c => c.Keys.GetString("focusedPanel") == "Outliner" });
            km.Add(new KeyBinding { Chord = del, CommandId = "Content.Delete", When = c => c.Keys.GetString("focusedPanel") == "ContentBrowser" });

            Assert.Equal("Outliner.Delete", km.Resolve(del, Ctx(Keys(("focusedPanel", "Outliner")))));
            Assert.Equal("Content.Delete", km.Resolve(del, Ctx(Keys(("focusedPanel", "ContentBrowser")))));
        }

        [Fact]
        public void Keymap_UserLayer_OverridesDefault()
        {
            var km = new Keymap();
            var chord = new KeyChord(ModKeys.Ctrl, "K");
            km.Add(new KeyBinding { Chord = chord, CommandId = "default.cmd", Layer = KeymapLayer.Default });
            km.Add(new KeyBinding { Chord = chord, CommandId = "user.cmd", Layer = KeymapLayer.User });

            Assert.Equal("user.cmd", km.Resolve(chord, Ctx()));
        }

        [Fact]
        public void Keymap_PrimaryChord_PrefersHigherLayer()
        {
            var km = new Keymap();
            km.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "S"), CommandId = "save", Layer = KeymapLayer.Default });
            km.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Alt, "S"), CommandId = "save", Layer = KeymapLayer.User });

            Assert.Equal(new KeyChord(ModKeys.Alt, "S"), km.PrimaryChord("save"));
        }

        [Fact]
        public void Keymap_RemoveCommand_DropsBindings()
        {
            var km = new Keymap();
            km.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl, "S"), CommandId = "save" });

            Assert.Equal(1, km.RemoveCommand("save"));
            Assert.Null(km.Resolve(new KeyChord(ModKeys.Ctrl, "S"), Ctx()));
            Assert.Null(km.PrimaryChord("save"));
        }
    }
}
