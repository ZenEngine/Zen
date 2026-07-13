using Avalonia.Threading;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>ランタイム起動/停止と GameObject 生成。Viewport メニュー + F5 系ショートカット。</summary>
    internal sealed class ViewportContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IKeymap _keymap;
        private readonly IMenuService _menus;
        private readonly ViewportService _viewport;
        private readonly RuntimeChannel _channel;

        public ViewportContribution(
            ICommandRegistry commands,
            IKeymap keymap,
            IMenuService menus,
            ViewportService viewport,
            RuntimeChannel channel)
        {
            _commands = commands;
            _keymap = keymap;
            _menus = menus;
            _viewport = viewport;
            _channel = channel;
        }

        public void Contribute()
        {
            // ランタイムからのコマンド転送(Ctrl+Z 等)。埋め込みビューポートはキーボードフォーカスが
            // ランタイム側にあり、そのままではエディタのグローバルショートカットが効かないため、
            // ランタイムがコマンド id(例: "Undo.Undo")を送り返し、ここでレジストリ経由で起動する。
            _channel.EditorCommandReceived += commandId =>
                Dispatcher.UIThread.Post(() => _commands.TryInvoke(commandId, new CommandContext()));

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
