using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// N2 移行(参照の型付き化)の不変条件: マテリアルのテクスチャ参照が
    /// Dependency Visitor に見える(= source ヘッダ ImportMap に機械生成される)こと。
    /// Guid 文字列は参照として数えない規約のため、型付き併記(MaterialNodePropertyRecord.Reference)が要。
    /// </summary>
    public class MaterialDependencyTests
    {
        private static MaterialAsset MakeAssetWithTexture(AssetId textureId)
        {
            var graph = new MaterialGraph();
            var sample = new TextureSampleNode { Texture = new HardAssetId<Texture2DAsset>(textureId) };
            graph.Add(sample);
            var asset = new MaterialAsset();
            asset.Graph = MaterialGraphDocument.FromGraph(graph);
            return asset;
        }

        [Fact]
        public void テクスチャ参照はDependencyVisitorに見える()
        {
            var id = new AssetId(0x71, 0x72);
            MaterialAsset asset = MakeAssetWithTexture(id);

            var deps = AssetDependencyVisitor.Visit(asset);

            Assert.Contains(deps, dep => dep.Id == id && dep.Kind == AssetRefKind.Hard);
        }

        [Fact]
        public void 保存でsourceヘッダのImportMapに参照が焼かれる()
        {
            var id = new AssetId(0x73, 0x74);
            MaterialAsset asset = MakeAssetWithTexture(id);
            var serializer = new AssetSerializer(new AssetTypeRegistry());

            byte[] bytes = serializer.Write(asset, new AssetId(0x1, 0x2), editorMetadata: null);

            string path = System.IO.Path.Combine(System.IO.Path.GetTempPath(),
                "zen-matdep-" + System.Guid.NewGuid().ToString("N") + ".znasset");
            try
            {
                System.IO.File.WriteAllBytes(path, bytes);
                Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
                Assert.Contains(header.Imports, import => import.Id == id && import.Kind == AssetRefKind.Hard);
            }
            finally
            {
                System.IO.File.Delete(path);
            }
        }

        [Fact]
        public void 型付き参照はラウンドトリップで復元される()
        {
            var id = new AssetId(0x75, 0x76);
            MaterialAsset asset = MakeAssetWithTexture(id);

            MaterialGraph restored = asset.ToGraph();

            TextureSampleNode node = restored.Nodes.OfType<TextureSampleNode>().Single();
            Assert.Equal(id, node.Texture.Value);
        }
    }
}
