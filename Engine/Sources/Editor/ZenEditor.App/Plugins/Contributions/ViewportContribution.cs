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

            // F = 選択をビューポートに収める。埋め込みビューポートはキーボードフォーカスがランタイム側にあり
            // (=ランタイムが直接 F を拾う)、ここで扱うのは Outliner / 詳細パネルにフォーカスがある場合。
            // ランタイムへ camera.frameselected を送り、選択の bounds 計算とカメラ移動はランタイムが行う。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.FrameSelected",
                Title = "Frame Selected",
                Category = "Viewport",
                Execute = ctx => { _ = _channel.SendConsoleCommandAsync("camera.frameselected"); },
            });
            _keymap.Add(new KeyBinding
            {
                Chord = new KeyChord(ModKeys.None, "F"),
                CommandId = "Viewport.FrameSelected",
                When = ctx =>
                {
                    string? panel = ctx.Keys.GetString("focusedPanel");
                    return panel == "Outliner" || panel == "Details";
                },
            });

            // 床グリッドの表示切替。真実はランタイム側の per-view 設定(viewport.grid は省略引数でトグル)。
            _commands.Register(new CommandDescriptor
            {
                Id = "Viewport.ToggleGrid",
                Title = "Show Grid",
                Category = "Viewport",
                Execute = ctx => { _ = _channel.SendConsoleCommandAsync("viewport.grid"); },
            });

            _menus.Menu("MainMenu/Viewport").Label("Viewport")
                .Section("Run")
                    .Add("Viewport.Launch")
                    .Add("Viewport.Stop")
                .Section("Show")
                    .Add("Viewport.ToggleGrid");
        }
    }
}
