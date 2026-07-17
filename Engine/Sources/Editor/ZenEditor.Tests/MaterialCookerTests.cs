using System;
using System.IO;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Material;
using ZenEditor.Material.Cook;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// MaterialCooker v2(.material → 生成 PS DXIL + パラメータブロック + メタデータ ZTBS)の検証。
    /// cook は本物の Zen-ShaderCompiler を起動して MeshMaterial テンプレート合成をコンパイルするため、
    /// このテストは「生成 Slang がテンプレートと整合してコンパイルできる」ことまで保証する
    /// (要: リポジトリ内の Engine/Binaries/tools/Zen-ShaderCompiler.exe と Engine/Shaders/Private)。
    /// </summary>
    public sealed class MaterialCookerTests : IDisposable
    {
        private readonly string _mat = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".cooked");

        [Fact]
        public void Cook_ConstantGraph_EmitsShaderAndParamBlock()
        {
            // グラフ: Vector3(0.2,0.4,0.6)→BaseColor, Constant(0.3)→Roughness(いずれもソースへ焼かれる定数)。
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 0.2f, Y = 0.4f, Z = 0.6f };
            var rough = new ConstantNode { Value = 0.3f };
            graph.Add(color);
            graph.Add(rough);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);

            CookedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.False(string.IsNullOrEmpty(cooked.SourceHash));
            Assert.Equal(3, header.BulkChunks.Count); // param / GBuffer PS / VisBuffer リゾルブ PS

            // パラメータ/テクスチャ無し → ブロックは生成側の `uint _unused` に対応する 4B。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(4, paramBlock.Length);

            // 生成 PS(G-Buffer 直描き / VisBuffer リゾルブ)はいずれも DXIL コンテナ('DXBC')。
            foreach (int chunk in new[] { (int)cooked.PixelShaderChunk, (int)cooked.ResolveShaderChunk })
            {
                byte[] dxil = ReadBulk(header, chunk);
                Assert.True(dxil.Length > 64);
                Assert.Equal((byte)'D', dxil[0]);
                Assert.Equal((byte)'X', dxil[1]);
                Assert.Equal((byte)'B', dxil[2]);
                Assert.Equal((byte)'C', dxil[3]);
            }
        }

        [Fact]
        public void Cook_TextureSample_RecordsTextureRefAtBlockOffset()
        {
            // グラフ: TextureSample → BaseColor。テクスチャはブロック内 uint(bindless SRV 欄)になる。
            var texId = new AssetId(0x1122334455667788UL, 0x99AABBCCDDEEFF00UL);
            var graph = new MaterialGraph();
            var sample = new TextureSampleNode { Texture = (AssetId<Texture2DAsset>)texId };
            graph.Add(sample);
            graph.Connect(sample.Outputs[1], graph.Output.BaseColor); // [1] = RGB(Float3)

            CookedMaterial cooked = CookGraph(graph, out AssetFileHeader header);

            Assert.Single(cooked.Textures);
            Assert.Equal(0u, cooked.Textures[0].Offset); // パラメータ無し → 先頭
            Assert.Equal(texId.Low, cooked.Textures[0].GuidLow);
            Assert.Equal(texId.High, cooked.Textures[0].GuidHigh);

            // ブロックのテクスチャ欄は invalid(0xFFFFFFFF)で焼かれる(解決はランタイム PostLoad)。
            byte[] paramBlock = ReadBulk(header, (int)cooked.ParamBlockChunk);
            Assert.Equal(4, paramBlock.Length);
            Assert.Equal(0xFFFFFFFFu, BitConverter.ToUInt32(paramBlock, 0));
        }

        [Fact]
        public void Cook_ParameterValueEdit_KeepsSourceHashStable()
        {
            // パラメータノードは値をソースへ焼かない(リフト済み)。値だけの編集は SourceHash 不変 =
            // PSO を共有し再コンパイルしない(AAA のマテリアル/インスタンス分離の前提)。
            CookedMaterial a = CookGraph(BuildParameterGraph(0.25f), out AssetFileHeader headerA);
            byte[] blockA = ReadBulk(headerA, (int)a.ParamBlockChunk);

            CookedMaterial b = CookGraph(BuildParameterGraph(0.75f), out AssetFileHeader headerB);
            byte[] blockB = ReadBulk(headerB, (int)b.ParamBlockChunk);

            Assert.Equal(a.SourceHash, b.SourceHash);                       // シェーダは同一
            Assert.Equal(0.25f, BitConverter.ToSingle(blockA, 0), 5);       // 値はブロック側で異なる
            Assert.Equal(0.75f, BitConverter.ToSingle(blockB, 0), 5);
        }

        private static MaterialGraph BuildParameterGraph(float metallic)
        {
            var graph = new MaterialGraph();
            var parameter = new ScalarParameterNode { ParameterName = "Metallic", Value = metallic };
            graph.Add(parameter);
            graph.Connect(parameter.Outputs[0], graph.Output.Metallic);
            return graph;
        }

        private CookedMaterial CookGraph(MaterialGraph graph, out AssetFileHeader header)
        {
            var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            File.WriteAllBytes(_mat, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));

            var cooker = new MaterialCooker(types);
            AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = _mat, OutputPath = _cooked });
            Assert.True(result.Success, string.Join("; ", result.Errors));

            Assert.True(AssetFile.TryReadHeader(_cooked, out header));
            byte[] payload = AssetFile.ReadPayload(_cooked, header);

            // payload は ZTBS(magic 'Z','T','B','S')。C++ ParseTaggedBinary と同一形式。
            Assert.True(payload.Length > 6 && payload[0] == (byte)'Z' && payload[1] == (byte)'T'
                && payload[2] == (byte)'B' && payload[3] == (byte)'S');

            var cooked = new TaggedBinarySerializer().DeserializeRuntime(payload, typeof(CookedMaterial)) as CookedMaterial;
            Assert.NotNull(cooked);
            return cooked!;
        }

        private byte[] ReadBulk(AssetFileHeader header, int chunkIndex)
        {
            Assert.InRange(chunkIndex, 0, header.BulkChunks.Count - 1);
            BulkChunkRef chunk = header.BulkChunks[chunkIndex];
            using FileStream stream = File.OpenRead(_cooked);
            stream.Seek((long)chunk.Offset, SeekOrigin.Begin);
            byte[] bytes = new byte[chunk.Size];
            int read = stream.Read(bytes, 0, bytes.Length);
            Assert.Equal(bytes.Length, read);
            return bytes;
        }

        public void Dispose()
        {
            try { File.Delete(_mat); } catch { }
            try { File.Delete(_cooked); } catch { }
        }
    }
}
