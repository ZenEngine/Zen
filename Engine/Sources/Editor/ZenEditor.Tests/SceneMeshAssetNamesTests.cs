using System.Text.Json;
using Xunit;
using ZenEditor.Core.Assets;

namespace ZenEditor.Tests
{
    /// <summary>
    /// シーンの取り込みで作るメッシュ資産の名前(<see cref="SceneMeshAssetNames"/>)。既定はノードの名前(従来どおり)、
    /// オプションでソースのメッシュの名前。メッシュ名はソースのまま = 同名の別ジオメトリがありうるので、上書きにならない名前にする。
    /// </summary>
    public sealed class SceneMeshAssetNamesTests
    {
        private static FbxSceneNode Node(string name, string meshName, string geometry) =>
            new() { Name = name, MeshName = meshName, Geometry = new FbxSceneGeometry { File = geometry } };

        [Fact]
        public void Default_UsesTheNodeName_EvenWhenAMeshNameExists()
        {
            var names = new SceneMeshAssetNames(SceneMeshAssetNaming.NodeName);
            Assert.Equal("BPP_Elevation_01_11", names.Resolve(Node("BPP_Elevation_01_11", "Venice_Env_sm_Wall", "geometry/0000.bin")));
            Assert.Equal("sm_Window_03_6", names.Resolve(Node("sm_Window_03_6", "Venice_Env_sm_Window", "geometry/0001.bin")));
            // 既定のオプションは NodeName(既存のシーンの再取り込みで資産名が変わらない)。
            Assert.Equal(SceneMeshAssetNaming.NodeName, new SceneImportOptions().MeshAssetNames);
        }

        [Fact]
        public void MeshName_UsesTheSourceMeshName_AndFallsBackToTheNodeName()
        {
            var names = new SceneMeshAssetNames(SceneMeshAssetNaming.MeshName);
            Assert.Equal("Venice_Env_sm_Wall", names.Resolve(Node("BPP_Elevation_01_11", "Venice_Env_sm_Wall", "geometry/0000.bin")));
            // メッシュ名が無い(空・空白)ソースはノードの名前。
            Assert.Equal("Cube_Node", names.Resolve(Node("Cube_Node", "", "geometry/0001.bin")));
            Assert.Equal("Other_Node", names.Resolve(Node("Other_Node", "   ", "geometry/0002.bin")));
        }

        [Fact]
        public void MeshName_SameNameForDifferentGeometry_GetsASuffix_InsteadOfOverwriting()
        {
            var names = new SceneMeshAssetNames(SceneMeshAssetNaming.MeshName);
            Assert.Equal("Wall", names.Resolve(Node("A", "Wall", "geometry/0000.bin")));
            Assert.Equal("Wall_2", names.Resolve(Node("B", "Wall", "geometry/0001.bin")));
            Assert.Equal("Wall_3", names.Resolve(Node("C", "Wall", "geometry/0002.bin")));
            // ファイル名として比べる = 大文字小文字だけ違う名前も同じ扱い(Windows で同じファイルになる)。
            Assert.Equal("wall_4", names.Resolve(Node("D", "wall", "geometry/0003.bin")));
            // 既に使われている名前(接尾辞つき)と同じメッシュ名が来ても、別のジオメトリなら避ける。
            Assert.Equal("Wall_2_2", names.Resolve(Node("E", "Wall_2", "geometry/0004.bin")));
            // メッシュ名が無くてノードの名前に落ちたものが、メッシュ名で付けた資産と同じ名前なら避ける。
            Assert.Equal("Wall_5", names.Resolve(Node("Wall", "", "geometry/0005.bin")));
        }

        [Fact]
        public void Manifest_ReadsMeshName_AndOldManifestsWithoutItStillLoad()
        {
            const string withMeshName = """{ "name": "BPP_1", "meshName": "Venice_Env_sm_Wall", "geometry": { "file": "geometry/0000.bin" } }""";
            FbxSceneNode? node = JsonSerializer.Deserialize<FbxSceneNode>(withMeshName);
            Assert.NotNull(node);
            Assert.Equal("Venice_Env_sm_Wall", node!.MeshName);
            Assert.Equal("BPP_1", node.Name);

            // メッシュ名を書かないインポータ(古い版・FBX)のマニフェスト: 空 = オプションが MeshName でもノードの名前になる。
            const string withoutMeshName = """{ "name": "BPP_1", "geometry": { "file": "geometry/0000.bin" } }""";
            FbxSceneNode? old = JsonSerializer.Deserialize<FbxSceneNode>(withoutMeshName);
            Assert.NotNull(old);
            Assert.Equal(string.Empty, old!.MeshName);
            Assert.Equal("BPP_1", new SceneMeshAssetNames(SceneMeshAssetNaming.MeshName).Resolve(old));
        }
    }
}
