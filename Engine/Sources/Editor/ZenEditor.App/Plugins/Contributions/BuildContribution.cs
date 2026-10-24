using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Ipc;
using ZenEditor.UI;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// MainMenu に "Build" を追加する。ベイク系(現状は GI プローブボリューム)の実体はランタイム側の
    /// コンソールコマンドで、エディタは要求を送るだけ(進捗・完了ログはランタイムの転送で Output Log に出る)。
    /// </summary>
    internal sealed class BuildContribution : IModuleContribution
    {
        /// <summary>ベイク要求の既定プローブ最小間隔[m](ランタイム側 gi.bakevolume の引数)。</summary>
        private const string ProbeSpacingMeters = "1";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly RuntimeChannel _channel;
        private readonly ILogService _log;

        public BuildContribution(
            ICommandRegistry commands,
            IMenuService menus,
            RuntimeChannel channel,
            ILogService log)
        {
            _commands = commands;
            _menus = menus;
            _channel = channel;
            _log = log;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "Build.Lighting",
                Title = "Build Lighting",
                Category = "Build",
                ExternallyInvocable = true, // CLI からもベイクを起動できるように(zen command invoke Build.Lighting)
                Execute = ctx =>
                {
                    _log.Log(LogLevel.Info, "Build Lighting: gi.bakevolume " + ProbeSpacingMeters, "Build");
                    _ = _channel.SendConsoleCommandAsync("gi.bakevolume " + ProbeSpacingMeters);
                },
            });

            // File/Edit/Viewport(=Core セクション先頭側)の後ろ、Window の前に置く。
            _menus.Menu(MenuIds.MainMenu).Section("Core")
                .AddSubMenu("Build", "MainMenu/Build", "Build", order: 35);

            _menus.Menu("MainMenu/Build").Label("Build").Section("Bake")
                .Add("Build.Lighting");
        }
    }
}
