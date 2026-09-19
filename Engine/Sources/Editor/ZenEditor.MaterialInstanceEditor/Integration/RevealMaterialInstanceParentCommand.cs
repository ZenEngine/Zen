using System;
using System.Linq;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.UI;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>
    /// コンテンツブラウザで選んだ Material Instance の親(Material / Material Instance)へジャンプする
    /// (「親を検索」)。親は <see cref="MaterialInstanceParentResolver"/> で引く(ロード済みならその値、
    /// 未ロードなら .znasset ヘッダの import から=エディタを開かずに済む)。
    /// 親が無い/解決できない/索引に無いときは項目を出さない。
    /// </summary>
    public static class RevealMaterialInstanceParentCommand
    {
        public const string Id = "MaterialInstance.RevealParent";
        private static readonly AssetTypeId MaterialInstanceTypeId = AssetTypeId.Hash("Zen.MaterialInstance"); // 'MATI'

        public static void Register(
            ICommandRegistry commands, IMenuService menus,
            IAssetRegistry registry, IContentBrowserNavigator navigator, Func<AssetId, AssetId> resolveParent)
        {
            bool CanReveal(CommandContext context) => ParentPathOf(context, registry, resolveParent) != null;

            commands.Register(new CommandDescriptor
            {
                Id = Id,
                Title = "親を検索",
                Category = "Material",
                CanExecute = CanReveal,
                Execute = context =>
                {
                    if (ParentPathOf(context, registry, resolveParent) is { } path)
                    {
                        navigator.RevealAsset(path);
                    }
                },
            });
            menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Navigate")
                .Add(Id, isVisible: CanReveal);
        }

        /// <summary>選択が単一の Material Instance で親が索引に居れば、その仮想パス。</summary>
        public static string? ParentPathOf(CommandContext context, IAssetRegistry registry, Func<AssetId, AssetId> resolveParent)
        {
            if (!context.IsSingle()
                || context.Selection.OfType<AssetViewItem>().FirstOrDefault() is not { IsFolder: false } item
                || item.TypeId != MaterialInstanceTypeId
                || !item.AssetId.IsValid)
            {
                return null;
            }
            AssetId parent = resolveParent(item.AssetId);
            return parent.IsValid && registry.TryGetAsset(parent, out AssetRecord record) ? record.Path : null;
        }
    }

    /// <summary>
    /// Material Instance の親を、エディタを開かずに引く。ロード済み(IAssetManager)ならその値、
    /// 未ロードなら .znasset ヘッダの imports のうち Material / Material Instance 型の最初の 1 件。
    /// MaterialInstanceEditorViewModel の親解決と同じ規則(単一の真実)。
    /// </summary>
    public sealed class MaterialInstanceParentResolver
    {
        private static readonly AssetTypeId MaterialTypeId = AssetTypeId.Hash("Zen.Material");         // 'MATL'
        private static readonly AssetTypeId MaterialInstanceTypeId = AssetTypeId.Hash("Zen.MaterialInstance"); // 'MATI'

        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;

        public MaterialInstanceParentResolver(IAssetManager assets, IAssetRegistry registry, IContentMount mount)
        {
            _assets = assets;
            _registry = registry;
            _mount = mount;
        }

        public AssetId Resolve(AssetId id)
        {
            if (_assets.TryGetUntyped(new AssetHandle(id), out Asset loaded))
            {
                return loaded is MaterialInstanceAsset instance ? instance.Parent : AssetId.Empty;
            }
            if (_registry.TryGetAsset(id, out AssetRecord record)
                && record.TypeId == MaterialInstanceTypeId
                && _mount.TryResolve(record.Path, out string realPath)
                && !string.IsNullOrEmpty(realPath)
                && AssetFile.TryReadHeader(realPath, out AssetFileHeader header))
            {
                foreach (AssetImport import in header.Imports)
                {
                    if (_registry.TryGetAsset(import.Id, out AssetRecord target)
                        && (target.TypeId == MaterialTypeId || target.TypeId == MaterialInstanceTypeId))
                    {
                        return import.Id;
                    }
                }
            }
            return AssetId.Empty;
        }
    }
}
