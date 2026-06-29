using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>ランタイム起動/停止と GameObject 生成。Viewport メニュー + F5 系ショートカット。</summary>
    internal sealed class ViewportContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ViewportService _viewport;

        public ViewportContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            ViewportService viewport)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _viewport = viewport;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Launch",
                Title = "Launch Runtime",
                Category = "Viewport",
                Execute = _ => _viewport.Start(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Stop",
                Title = "Stop Runtime",
                Category = "Viewport",
                Execute = _ => _viewport.Stop(),
            });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F5"), CommandId = "Viewport.Launch" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Shift, "F5"), CommandId = "Viewport.Stop" });

            _menus.Menu("MainMenu/Viewport").Label("Viewport")
                .Section("Run")
                    .Add("Viewport.Launch")
                    .Add("Viewport.Stop");
        }
    }
}
