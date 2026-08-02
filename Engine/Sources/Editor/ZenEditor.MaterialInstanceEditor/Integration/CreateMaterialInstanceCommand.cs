using System.IO;
using System.Linq;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;
using ZenEditor.Material;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>
    /// コンテンツブラウザで選んだ Material / Material Instance から、それを親とするインスタンスを
    /// 同フォルダへ作る。親参照は最初の書き出し前(<c>configure</c>)に入る — 親なしの中間状態を
    /// 索引と cook に見せない。
    /// </summary>
    public static class CreateMaterialInstanceCommand
    {
        public const string Id = "MaterialInstance.CreateFromMaterial";

        private const uint MaterialTypeId = 0x4D41544Cu;         // 'MATL'
        private const uint MaterialInstanceTypeId = 0x4D415449u; // 'MATI'

        public static void Register(ICommandRegistry commands, IMenuService menus, IAssetTools tools)
        {
            commands.Register(new CommandDescriptor
            {
                Id = Id,
                Title = "Create Material Instance",
                Category = "Material",
                CanExecute = CanCreate,
                Execute = context =>
                {
                    if (SelectedMaterialish(context) is not { } item)
                    {
                        return;
                    }
                    tools.CreateAsset(
                        SubclassOf<Asset>.Of<MaterialInstanceAsset>(),
                        ParentFolderOf(item.VirtualPath),
                        Path.GetFileNameWithoutExtension(item.VirtualPath) + "_Inst",
                        asset => ((MaterialInstanceAsset)asset).Parent = item.AssetId);
                },
            });

            menus.Menu(MenuIds.ContentBrowserContextMenu).Section("Create")
                .Add(Id, isVisible: CanCreate);
        }

        private static bool CanCreate(CommandContext context) => SelectedMaterialish(context) != null;

        /// <summary>単一選択かつ Material / Material Instance のときだけ有効(型は .znasset ヘッダ由来)。</summary>
        private static AssetViewItem? SelectedMaterialish(CommandContext context) =>
            context.IsSingle()
            && context.Selection.OfType<AssetViewItem>().FirstOrDefault() is
                { IsFolder: false } item
            && (item.TypeId == MaterialTypeId || item.TypeId == MaterialInstanceTypeId)
            && item.AssetId.IsValid
                ? item
                : null;

        private static string ParentFolderOf(string virtualPath)
        {
            int i = virtualPath.LastIndexOf('/');
            return i <= 0 ? "/" : virtualPath.Substring(0, i);
        }
    }
}
