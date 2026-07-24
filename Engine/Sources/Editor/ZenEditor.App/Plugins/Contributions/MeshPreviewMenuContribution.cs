using ZenEditor.App.ViewModels;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// メッシュプレビューウィンドウのコマンド実行文脈。ウィンドウごとに VM が違うため、
    /// グローバルコマンドは <see cref="CommandContext.Source"/> 経由でこの record を受け取り
    /// 「そのウィンドウの VM」を操作する(MaterialEditor と同じ per-window ルーティング)。
    /// </summary>
    public sealed record MeshPreviewCommandContext(MeshPreviewViewModel Vm);

    /// <summary>
    /// メッシュプレビューのメニューバー(コリジョン生成/表示トグル)を中央レジストリへ登録する。
    /// 項目の真実はここ(配置)+ ICommandRegistry(実行)で、ウィンドウ側は
    /// <see cref="MenuId"/> を Build して描画するだけ(MainWindow/MaterialEditor と同型)。
    /// </summary>
    public sealed class MeshPreviewMenuContribution : IModuleContribution
    {
        public const string MenuId = "MeshPreview.MainMenu";
        public const string CollisionMenuId = "MeshPreview.MainMenu/Collision";
        public const string ViewMenuId = "MeshPreview.MainMenu/View";

        public const string GenerateSingleHullCommandId = "MeshPreview.Collision.GenerateSingleHull";
        public const string GenerateAutoConvexCommandId = "MeshPreview.Collision.GenerateAutoConvex";
        public const string ClearCollisionCommandId = "MeshPreview.Collision.Clear";
        public const string ToggleCollisionViewCommandId = "MeshPreview.View.Collision";
        public const string ToggleEnvironmentCommandId = "MeshPreview.View.Environment";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;

        public MeshPreviewMenuContribution(ICommandRegistry commands, IMenuService menus)
        {
            _commands = commands;
            _menus = menus;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = GenerateSingleHullCommandId,
                Title = "凸包を生成(Single Hull・即時)",
                Category = "MeshPreview",
                CanExecute = ctx => Vm(ctx) is { IsGeneratingCollision: false },
                Execute = ctx => Vm(ctx)?.GenerateSingleHullCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = GenerateAutoConvexCommandId,
                Title = "自動凸包分解(CoACD・低速)",
                Category = "MeshPreview",
                CanExecute = ctx => Vm(ctx) is { IsGeneratingCollision: false },
                Execute = ctx => Vm(ctx)?.GenerateAutoConvexCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = ClearCollisionCommandId,
                Title = "コリジョンを削除",
                Category = "MeshPreview",
                CanExecute = ctx => Vm(ctx) is { IsGeneratingCollision: false },
                Execute = ctx => Vm(ctx)?.ClearCollisionCommand.Execute(null),
            });
            _commands.Register(new CommandDescriptor
            {
                Id = ToggleCollisionViewCommandId,
                Title = "コリジョン表示",
                Category = "MeshPreview",
                CanExecute = ctx => Vm(ctx) != null,
                Execute = ctx => { if (Vm(ctx) is { } vm) { vm.CollisionVisible = !vm.CollisionVisible; } },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = ToggleEnvironmentCommandId,
                Title = "HDRI 環境",
                Category = "MeshPreview",
                CanExecute = ctx => Vm(ctx) != null,
                Execute = ctx => { if (Vm(ctx) is { } vm) { vm.EnvironmentEnabled = !vm.EnvironmentEnabled; } },
            });

            _menus.Menu(MenuId)
                .SubMenu("Collision", CollisionMenuId, "コリジョン")
                .SubMenu("View", ViewMenuId, "表示");

            _menus.Menu(CollisionMenuId).Label("コリジョン")
                .Section("Generate")
                .Add(GenerateSingleHullCommandId)
                .Add(GenerateAutoConvexCommandId)
                .Section("Clear")
                .Add(ClearCollisionCommandId);

            _menus.Menu(ViewMenuId).Label("表示")
                .Section("Toggles")
                .Add(ToggleCollisionViewCommandId,
                    isChecked: ctx => Vm(ctx)?.CollisionVisible ?? false)
                .Add(ToggleEnvironmentCommandId,
                    isChecked: ctx => Vm(ctx)?.EnvironmentEnabled ?? false);
        }

        private static MeshPreviewViewModel? Vm(CommandContext ctx)
            => (ctx.Source as MeshPreviewCommandContext)?.Vm;
    }
}
