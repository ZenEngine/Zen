using System;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Extensibility;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// テクスチャエディタのコマンド実行文脈。タブごとに対象アセットが違うため、グローバル
    /// コマンドは <see cref="CommandContext.Source"/> 経由でこの record を受け取り
    /// 「そのタブのアセット」を操作する(MeshPreview / PrefabEditor と同じ per-window ルーティング)。
    /// </summary>
    public sealed record TextureEditorCommandContext(
        Texture2DAsset Texture, IAssetManager Assets, Action Close);

    /// <summary>
    /// テクスチャエディタのメニューバー(File: 保存/閉じる)を中央レジストリへ登録する。
    /// 項目の真実はここ(配置)+ ICommandRegistry(実行)で、エディタ側は
    /// <see cref="MenuId"/> を Build して EditorTab.MenuItems へ載せるだけ。
    /// </summary>
    public sealed class TextureEditorMenuContribution : IModuleContribution
    {
        public const string MenuId = "TextureEditor.MainMenu";
        public const string FileMenuId = "TextureEditor.MainMenu/File";

        public const string SaveCommandId = "TextureEditor.File.Save";
        public const string CloseCommandId = "TextureEditor.File.Close";

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;

        public TextureEditorMenuContribution(ICommandRegistry commands, IMenuService menus)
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
                Category = "TextureEditor",
                CanExecute = ctx => Ctx(ctx) is { Texture.AssetId.IsValid: true },
                Execute = ctx =>
                {
                    if (Ctx(ctx) is { } c && c.Texture.AssetId.IsValid)
                    {
                        _ = c.Assets.SaveAsync(c.Texture);
                    }
                },
            });
            _commands.Register(new CommandDescriptor
            {
                Id = CloseCommandId,
                Title = "閉じる",
                Category = "TextureEditor",
                CanExecute = ctx => Ctx(ctx) != null,
                Execute = ctx => Ctx(ctx)?.Close(),
            });

            _menus.Menu(MenuId).SubMenu("File", FileMenuId, "File");
            _menus.Menu(FileMenuId).Label("File")
                .Section("Save")
                .Add(SaveCommandId)
                .Section("Close")
                .Add(CloseCommandId);
        }

        private static TextureEditorCommandContext? Ctx(CommandContext ctx)
            => ctx.Source as TextureEditorCommandContext;
    }
}
