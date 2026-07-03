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
    /// MaterialCooker(.material → 固定 GpuMaterial 中間形式 CookedMaterial・tagged binary)の還元検証。
    /// payload は ZTBS で、ランタイム C++ が名前で読むのと同じ形式(ここでは C# で往復して値を確認)。
    /// </summary>
    public sealed class MaterialCookerTests : IDisposable
    {
        private readonly string _mat = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".znasset");
        private readonly string _cooked = Path.Combine(Path.GetTempPath(), "ZenMatCook_" + Guid.NewGuid().ToString("N") + ".cooked");

        [Fact]
        public void Cook_ConstantBaseColorAndRoughness_WritesTaggedRecord()
        {
            // グラフ: Vector3(0.2,0.4,0.6)→BaseColor, Constant(0.3)→Roughness。
            var graph = new MaterialGraph();
            var color = new Vector3Node { X = 0.2f, Y = 0.4f, Z = 0.6f };
            var rough = new ConstantNode { Value = 0.3f };
            graph.Add(color);
            graph.Add(rough);
            graph.Connect(color.Outputs[0], graph.Output.BaseColor);
            graph.Connect(rough.Outputs[0], graph.Output.Roughness);

            var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            File.WriteAllBytes(_mat, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));

            var cooker = new MaterialCooker(types);
            AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = _mat, OutputPath = _cooked });
            Assert.True(result.Success);

            Assert.True(AssetFile.TryReadHeader(_cooked, out AssetFileHeader header));
            byte[] payload = AssetFile.ReadPayload(_cooked, header);

            // payload は ZTBS(magic 'Z','T','B','S')。C++ ParseTaggedBinary と同一形式。
            Assert.True(payload.Length > 6 && payload[0] == (byte)'Z' && payload[1] == (byte)'T'
                && payload[2] == (byte)'B' && payload[3] == (byte)'S');

            // 名前で引ける(= ランタイム C++ が読むのと同じ)ことを C# 往復で確認。
            var cooked = new TaggedBinarySerializer().DeserializeRuntime(payload, typeof(CookedMaterial)) as CookedMaterial;
            Assert.NotNull(cooked);
            Assert.Equal(0.2f, cooked!.BaseColorR, 5);
            Assert.Equal(0.4f, cooked.BaseColorG, 5);
            Assert.Equal(0.6f, cooked.BaseColorB, 5);
            Assert.Equal(1.0f, cooked.BaseColorA, 5);
            Assert.Equal(0.3f, cooked.Roughness, 5);
            Assert.Equal(0.0f, cooked.Metallic, 5);   // 未接続=既定 0
            Assert.Equal(0UL, cooked.AlbedoTexLow);
            Assert.Equal(0UL, cooked.AlbedoTexHigh);
        }

        [Fact]
        public void Cook_TextureSampleBaseColor_WritesAlbedoGuid()
        {
            // グラフ: TextureSample(texId 参照)→ BaseColor。cook は参照テクスチャ Guid を albedo に載せる。
            var texId = new AssetId(0x1122334455667788UL, 0x99AABBCCDDEEFF00UL);
            var graph = new MaterialGraph();
            var sample = new TextureSampleNode { Texture = (AssetId<Texture2DAsset>)texId };
            graph.Add(sample);
            graph.Connect(sample.Outputs[0], graph.Output.BaseColor);

            var asset = new MaterialAsset { Graph = MaterialGraphDocument.FromGraph(graph) };

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            File.WriteAllBytes(_mat, new AssetSerializer(types).Write(asset, AssetId.New(), editorMetadata: null));

            var cooker = new MaterialCooker(types);
            AssetCookResult result = cooker.Cook(new AssetCookContext { AssetFilePath = _mat, OutputPath = _cooked });
            Assert.True(result.Success);

            byte[] payload = AssetFile.ReadPayload(_cooked, ReadHeader(_cooked));
            var cooked = new TaggedBinarySerializer().DeserializeRuntime(payload, typeof(CookedMaterial)) as CookedMaterial;
            Assert.NotNull(cooked);
            // albedo テクスチャ Guid(Low/High)が保存され、ランタイム C++ が同名で引ける(→ Guid→SRV 解決の入力)。
            Assert.Equal(texId.Low, cooked!.AlbedoTexLow);
            Assert.Equal(texId.High, cooked.AlbedoTexHigh);
            // BaseColor はテクスチャ由来=白(色は runtime のサンプルで決まる)。
            Assert.Equal(1.0f, cooked.BaseColorR, 5);
        }

        private static AssetFileHeader ReadHeader(string path)
        {
            Assert.True(AssetFile.TryReadHeader(path, out AssetFileHeader header));
            return header;
        }

        public void Dispose()
        {
            try { File.Delete(_mat); } catch { }
            try { File.Delete(_cooked); } catch { }
        }
    }
}
