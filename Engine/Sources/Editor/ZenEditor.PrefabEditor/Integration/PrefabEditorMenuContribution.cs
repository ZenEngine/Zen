using System;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;
using ZenEditor.PrefabEditor.ViewModels;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// Prefab エディタのコマンド実行文脈。タブごとに VM が違うため、グローバルコマンドは
    /// <see cref="CommandContext.Source"/> 経由でこの record を受け取り「そのタブの VM」を操作する
    /// (MeshPreview / MaterialEditor と同じ per-window ルーティング)。
    /// </summary>
    public sealed record PrefabEditorCommandContext(PrefabEditorViewModel Vm, Action? CloseWindow);

    /// <summary>
    /// Prefab エディタのメニューバー(File: 保存/閉じる)を中央レジストリへ登録する。
    /// 項目の真実はここ(配置)+ ICommandRegistry(実行)で、VM 側は
    /// <see cref="MenuId"/> を Build して描画するだけ(MeshPreview と同型)。
    /// </summary>
    public sealed class PrefabEditorMenuContribution : IModuleContribution
    {
        public const string MenuId = "PrefabEditor.MainMenu";
        public const string FileMenuId = "PrefabEditor.MainMenu/File";

        public const string SaveCommandId = "PrefabEditor.File.Save";
        public const string CloseCommandId = "PrefabEditor.File.Close";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;

        public PrefabEditorMenuContribution(ICommandRegistry commands, IMenuService menus)
        {
            _commands = commands;
            _menus = menus;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = SaveCommandId,
                Title = "保存",
                Category = "PrefabEditor",
                CanExecute = ctx => Vm(ctx) != null,
                Execute = ctx => Vm(ctx)?.SaveCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = CloseCommandId,
                Title = "閉じる",
                Category = "PrefabEditor",
                CanExecute = ctx => Close(ctx) != null,
                Execute = ctx => Close(ctx)?.Invoke(),
            });

            _menus.Menu(MenuId).SubMenu("File", FileMenuId, "File");
            _menus.Menu(FileMenuId).Label("File")
                .Section("Save")
                .Add(SaveCommandId)
                .Section("Close")
                .Add(CloseCommandId);
        }

        private static PrefabEditorViewModel? Vm(CommandContext ctx)
            => (ctx.Source as PrefabEditorCommandContext)?.Vm;

        private static Action? Close(CommandContext ctx)
            => (ctx.Source as PrefabEditorCommandContext)?.CloseWindow;
    }
}
