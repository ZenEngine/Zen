using ZenEditor.App.Viewport;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>ランタイム起動/停止と GameObject 生成。Viewport メニュー + F5 系ショートカット。</summary>
    internal sealed class ViewportContribution : IEditorContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ViewportService _viewport;
        private readonly RuntimeIpc _ipc;

        public ViewportContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            ViewportService viewport,
            RuntimeIpc ipc)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _viewport = viewport;
            _ipc = ipc;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Launch", Title = "Launch Runtime", Category = "Viewport",
                Execute = _ => _viewport.Start(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.Stop", Title = "Stop Runtime", Category = "Viewport",
                Execute = _ => _viewport.Stop(),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.CreateGameObject", Title = "Create GameObject", Category = "Viewport",
                Execute = _ => _ipc.CreateGameObjectAsync("New GameObject"),
            });

            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.None, "F5"), CommandId = "Viewport.Launch" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Shift, "F5"), CommandId = "Viewport.Stop" });
            _keymap.Add(new KeyBinding { Chord = new KeyChord(ModKeys.Ctrl | ModKeys.Shift, "N"), CommandId = "Viewport.CreateGameObject" });

            _menus.Menu("MainMenu/Viewport").Label("Viewport")
                .Section("Run")
                    .Add("Viewport.Launch")
                    .Add("Viewport.Stop")
                .Section("Ipc")
                    .Add("Viewport.CreateGameObject");
        }
    }
}
