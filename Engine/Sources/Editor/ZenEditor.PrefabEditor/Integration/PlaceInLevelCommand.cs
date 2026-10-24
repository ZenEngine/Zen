using System.Linq;
using ZenEditor.ContentBrowser;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.Prefab;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// コンテンツブラウザで選んだ Prefab を、開いているレベルへ配置する。
    ///
    /// 配置されるのは**派生エンティティ**(レベルには参照 + 上書きしか保存されない)。生成は
    /// <see cref="EntityDocument.ApplyLocalChanges"/> で 1 Undo エントリにまとまり、SceneSync が
    /// エンティティ単位で追従する。
    /// </summary>
    public static class PlaceInLevelCommand
    {
        public const string Id = "Prefab.PlaceInLevel";

        /// <summary>Prefab の wire 型 ID(<see cref="PrefabAsset"/> の <c>[AssetType]</c> と一致)。</summary>
        private static readonly AssetTypeId PrefabTypeId = AssetTypeId.Hash("Zen.Prefab");

        public static void Register(
            ICommandRegistry commands, IMenuService menus, ISceneService scene, PrefabLevelExtension extension)
        {
            commands.Register(new CommandDescriptor
            {
                Id = Id,
                Title = "Place in Level",
                Category = "Prefab",
                CanExecute = context => scene.ActiveDocument != null && context.AllAssetsOfType(PrefabTypeId),
                Execute = context =>
                {
                    if (scene.ActiveDocument is not { } document)
                    {
                        return;
                    }
                    foreach (AssetViewItem asset in context.Assets().ToList())
                    {
                        extension.Instantiate(
                            document, asset.AssetId, EntityId.None, document.Asset.Entities.Count);
                    }
                },
            });

            menus.Menu("ContentBrowser.ContextMenu").Section("Prefab").Add(Id);
        }
    }
}
