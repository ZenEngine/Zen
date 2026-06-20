using System;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins
{
    /// <summary>プラグインへ公開されるエディタ機能のファサード実装。</summary>
    internal sealed class EditorHost : IEditorHost
    {
        public IServiceProvider Services { get; }
        public ICommandRegistry Commands { get; }
        public IKeymap Keymap { get; }
        public IMenuService Menus { get; }

        public EditorHost(IServiceProvider services)
        {
            Services = services;
            Commands = services.GetRequiredService<ICommandRegistry>();
            Keymap = services.GetRequiredService<IKeymap>();
            Menus = services.GetRequiredService<IMenuService>();
        }
    }
}
