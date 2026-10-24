using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;
using ZenEditor.Ipc;
using ZenEditor.UI;

namespace ZenEditor.XeSS
{
    /// <summary>
    /// XeSS プラグインのエディタ側(Docs/Design/Plugins.md §5)。エディタのプロセスに載り、ランタイムのプロセスの
    /// XeSS(Game モジュール XessUpscaler)とはコンソールコマンドの契約(<c>r.XeSS</c>)だけで話す。
    /// 実行中の Renderer やノードには触らない。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class XessEditorModule : IModule
    {
        public string Name => "XeSS";

        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, XessEditorContribution>();
        }
    }

    internal sealed class XessEditorContribution : IModuleContribution
    {
        public const string EnableCommandId = "XeSS.Enable";
        public const string DisableCommandId = "XeSS.Disable";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly RuntimeChannel _channel;

        public XessEditorContribution(ICommandRegistry commands, IMenuService menus, RuntimeChannel channel)
        {
            _commands = commands;
            _menus = menus;
            _channel = channel;
        }

        public void Contribute()
        {
            // r.XeSS 1 は r.AA 3(External)を含意する(ランタイム側の CVar コールバック)。
            _commands.Register(new CommandDescriptor
            {
                Id = EnableCommandId,
                Title = "XeSS 超解像を有効にする",
                Category = "Rendering",
                Execute = context => { _ = _channel.SendConsoleCommandAsync("r.XeSS 1"); },
                ExternallyInvocable = true,
            });
            _commands.Register(new CommandDescriptor
            {
                Id = DisableCommandId,
                Title = "XeSS 超解像を無効にする",
                Category = "Rendering",
                Execute = context => { _ = _channel.SendConsoleCommandAsync("r.XeSS 0"); },
                ExternallyInvocable = true,
            });

            _menus.Menu(MenuIds.MainMenu).Section("Plugins")
                .AddSubMenu("Tools", "MainMenu/Tools", "Tools", order: 500);
            _menus.Menu("MainMenu/Tools").Label("Tools").Section("XeSS")
                .Add(EnableCommandId)
                .Add(DisableCommandId);
        }
    }
}
