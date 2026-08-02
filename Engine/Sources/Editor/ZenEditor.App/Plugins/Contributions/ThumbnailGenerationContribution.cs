using System.Collections.Generic;
using System.Linq;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;
using ZenEditor.UI.Services;

namespace ZenEditor.App.Plugins.Contributions
{
    /// <summary>
    /// コンテンツブラウザ右クリック > Generate Thumbnail のコマンド/メニュー配線。
    /// 実処理(パス登録 → RenderAssetThumbnailMsg 送信 → 返信の JPEG 後書き)は
    /// <see cref="IThumbnailGenerationService"/>。ランタイム未起動時はコマンド無効
    /// (エディタセッション中の生成機能)。手動要求は dedupe をバイパスし既存サムネイルも再生成する。
    /// </summary>
    internal sealed class ThumbnailGenerationContribution : IModuleContribution
    {
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IThumbnailGenerationService _generation;
        private readonly ILogService _log;

        public ThumbnailGenerationContribution(
            ICommandRegistry commands,
            IMenuService menus,
            IThumbnailGenerationService generation,
            ILogService log)
        {
            _commands = commands;
            _menus = menus;
            _generation = generation;
            _log = log;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = "ContentBrowser.GenerateThumbnail",
                Title = "Generate Thumbnail",
                Category = "Content Browser",
                CanExecute = ctx => _generation.IsAvailable && SelectedAssets(ctx).Any(),
                Execute = ctx =>
                {
                    int requested = 0;
                    foreach (AssetViewItem item in SelectedAssets(ctx))
                    {
                        _generation.Request(item.AssetId, item.TypeId, userInitiated: true);
                        requested++;
                    }
                    if (requested > 0)
                    {
                        _log.Log(LogLevel.Info,
                            $"サムネイル生成を要求しました({requested} 件)", category: "Thumbnail");
                    }
                },
            });
            _menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Asset")
                .Add("ContentBrowser.GenerateThumbnail",
                    isVisible: ctx => SelectedAssets(ctx).Any());
        }

        // 選択中の生成対象アセット(メッシュ/Prefab/マテリアルのみ。フォルダ・他型は対象外)。
        private IEnumerable<AssetViewItem> SelectedAssets(CommandContext ctx) =>
            ctx.Selection.OfType<AssetViewItem>()
                .Where(i => !i.IsFolder && i.AssetId.IsValid && _generation.CanGenerate(i.TypeId));
    }
}
