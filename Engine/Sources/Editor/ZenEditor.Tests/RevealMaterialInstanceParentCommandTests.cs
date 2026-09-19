using System;
using System.Collections.Generic;
using Xunit;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.MaterialInstanceEditor.Integration;
using ZenEditor.UI;

namespace ZenEditor.Tests
{
    /// <summary>コンテンツブラウザの「親を検索」: 単一の Material Instance で、親が索引に居るときだけ親の仮想パスを返す。</summary>
    public class RevealMaterialInstanceParentCommandTests
    {
        private static readonly AssetTypeId Matl = AssetTypeId.Hash("Zen.Material");
        private static readonly AssetTypeId Mati = AssetTypeId.Hash("Zen.MaterialInstance");

        private sealed class FakeRegistry : IAssetRegistry
        {
            public readonly Dictionary<AssetId, AssetRecord> Records = new();
            public IEnumerable<AssetRecord> Enumerate() => Records.Values;
            public bool TryGetAsset(string virtualPath, out AssetRecord record)
            {
                foreach (AssetRecord r in Records.Values)
                {
                    if (r.Path == virtualPath) { record = r; return true; }
                }
                record = default;
                return false;
            }
            public bool TryGetAsset(AssetId id, out AssetRecord record) => Records.TryGetValue(id, out record);
        }

        private static AssetViewItem Item(string path, AssetTypeId typeId, AssetId id) =>
            new(new ContentItem(System.IO.Path.GetFileNameWithoutExtension(path), path, ContentItemKind.Asset, path, typeId, id));

        private static CommandContext Selection(params object[] items) => new() { Selection = items };

        [Fact]
        public void ReturnsParentPath_ForSingleInstanceWithKnownParent()
        {
            AssetId parent = AssetId.New(), child = AssetId.New();
            var registry = new FakeRegistry();
            registry.Records[parent] = new AssetRecord("/Game/Materials/M_Base.znasset", parent, Matl);
            registry.Records[child] = new AssetRecord("/Game/Materials/MI_Red.znasset", child, Mati);
            AssetId Resolve(AssetId id) => id == child ? parent : AssetId.Empty;

            string? path = RevealMaterialInstanceParentCommand.ParentPathOf(
                Selection(Item("/Game/Materials/MI_Red.znasset", Mati, child)), registry, Resolve);

            Assert.Equal("/Game/Materials/M_Base.znasset", path);
        }

        [Fact]
        public void ReturnsNull_ForMaterial_MultiSelection_Folder_OrUnknownParent()
        {
            AssetId material = AssetId.New(), orphan = AssetId.New(), ghost = AssetId.New();
            var registry = new FakeRegistry();
            registry.Records[material] = new AssetRecord("/Game/M.znasset", material, Matl);
            registry.Records[orphan] = new AssetRecord("/Game/MI_Orphan.znasset", orphan, Mati);
            registry.Records[ghost] = new AssetRecord("/Game/MI_Ghost.znasset", ghost, Mati);
            AssetId Resolve(AssetId id) => id == ghost ? AssetId.New() /* 索引に無い親 */ : AssetId.Empty;

            // Material 自体は対象外。
            Assert.Null(RevealMaterialInstanceParentCommand.ParentPathOf(Selection(Item("/Game/M.znasset", Matl, material)), registry, Resolve));
            // 親なし。
            Assert.Null(RevealMaterialInstanceParentCommand.ParentPathOf(Selection(Item("/Game/MI_Orphan.znasset", Mati, orphan)), registry, Resolve));
            // 親が索引に無い。
            Assert.Null(RevealMaterialInstanceParentCommand.ParentPathOf(Selection(Item("/Game/MI_Ghost.znasset", Mati, ghost)), registry, Resolve));
            // 複数選択。
            Assert.Null(RevealMaterialInstanceParentCommand.ParentPathOf(
                Selection(Item("/Game/MI_Orphan.znasset", Mati, orphan), Item("/Game/MI_Ghost.znasset", Mati, ghost)), registry, Resolve));
            // フォルダ。
            var folder = new AssetViewItem(new ContentItem("Materials", "/Game/Materials", ContentItemKind.Folder));
            Assert.Null(RevealMaterialInstanceParentCommand.ParentPathOf(Selection(folder), registry, Resolve));
        }
    }
}
