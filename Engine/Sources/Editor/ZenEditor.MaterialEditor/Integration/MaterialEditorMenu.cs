using System;
using System.Linq;
using ZenEditor.Extensibility;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.MaterialEditor.Integration
{
    /// <summary>
    /// マテリアルエディタのメニューコマンドが操作する対象。コマンドは <see cref="CommandContext.Source"/>
    /// にこれを載せて受け取り、対象ウィンドウのグラフ VM / クローズ操作へアクセスする。
    /// (ウィンドウ実体は持たない — コマンド層を Avalonia 非依存に保つ。)
    /// </summary>
    public sealed record MaterialEditorCommandContext(MaterialGraphViewModel Graph, Action? CloseWindow);

    /// <summary>
    /// マテリアルエディタの MenuBar を本体と同じ三層(コマンド / 配置 / 描画)で構築するための登録。
    /// 本体 <see cref="ICommandRegistry"/> にコマンドを、<see cref="IMenuService"/> に配置を登録する
    /// (CoreShellContribution から一度だけ呼ぶ)。各ウィンドウのメニューはこの menuId を Build して描画する。
    /// </summary>
    public static class MaterialEditorMenu
    {
        public const string MenuId = "MaterialEditor.MainMenu";
        public const string FileMenuId = "MaterialEditor.MainMenu/File";
        public const string EditMenuId = "MaterialEditor.MainMenu/Edit";
        public const string AddMenuId = "MaterialEditor.MainMenu/Add";

        public const string CompileCommandId = "MaterialEditor.Compile";
        public const string SaveCommandId = "MaterialEditor.Save";
        public const string CloseCommandId = "MaterialEditor.Close";
        public const string DeleteCommandId = "MaterialEditor.DeleteSelection";

        /// <summary>ノード追加コマンドの ID(カタログ項目ごと)。</summary>
        public static string AddCommandId(NodeCatalogEntry entry) =>
            "MaterialEditor.Add." + entry.DisplayName.Replace(" ", string.Empty);

        public static void Register(ICommandRegistry commands, IMenuService menus)
        {
            commands.Register(new CommandDescriptor
            {
                Id = CompileCommandId,
                Title = "Compile",
                Category = "Material",
                CanExecute = ctx => Graph(ctx) != null,
                Execute = ctx => Graph(ctx)?.CompileCommand.Execute(null),
            });
            commands.Register(new CommandDescriptor
            {
                Id = SaveCommandId,
                Title = "Save",
                Category = "Material",
                CanExecute = ctx => Graph(ctx)?.AssetId.IsValid ?? false,
                Execute = ctx => Graph(ctx)?.SaveCommand.Execute(null),
            });
            commands.Register(new CommandDescriptor
            {
                Id = CloseCommandId,
                Title = "Close",
                Category = "Material",
                CanExecute = ctx => Ctx(ctx)?.CloseWindow != null,
                Execute = ctx => Ctx(ctx)?.CloseWindow?.Invoke(),
            });
            commands.Register(new CommandDescriptor
            {
                Id = DeleteCommandId,
                Title = "Delete Selected Nodes",
                Category = "Material",
                CanExecute = ctx => Graph(ctx)?.SelectedNodes.Any(n => n.CanDelete) ?? false,
                Execute = ctx => Graph(ctx)?.DeleteSelectionCommand.Execute(null),
            });

            foreach (NodeCatalogEntry entry in NodeCatalog.Entries)
            {
                NodeCatalogEntry captured = entry;
                commands.Register(new CommandDescriptor
                {
                    Id = AddCommandId(captured),
                    Title = captured.DisplayName,
                    Category = "Material Add",
                    CanExecute = ctx => Graph(ctx) != null,
                    Execute = ctx => Graph(ctx)?.SpawnNodeCommand.Execute(captured),
                });
            }

            // 配置(commandId を参照するだけ)。
            menus.Menu(MenuId).Section("Root")
                .AddSubMenu("File", FileMenuId, "File")
                .AddSubMenu("Edit", EditMenuId, "Edit")
                .AddSubMenu("Add", AddMenuId, "Add");

            menus.Menu(FileMenuId).Label("File")
                .Section("File").Add(SaveCommandId)
                .Section("Build").Add(CompileCommandId)
                .Section("Close").Add(CloseCommandId);

            menus.Menu(EditMenuId).Label("Edit").Section()
                .Add(DeleteCommandId);

            IMenuSection add = menus.Menu(AddMenuId).Label("Add").Section();
            foreach (NodeCatalogEntry entry in NodeCatalog.Entries)
            {
                add.Add(AddCommandId(entry), label: entry.DisplayName);
            }
        }

        private static MaterialEditorCommandContext? Ctx(CommandContext ctx) =>
            ctx.Source as MaterialEditorCommandContext;

        private static MaterialGraphViewModel? Graph(CommandContext ctx) =>
            (ctx.Source as MaterialEditorCommandContext)?.Graph;
    }
}
