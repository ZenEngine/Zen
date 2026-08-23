using System;
using System.IO;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Material;
using ZenEditor.Material.Compiler;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.MaterialEditor.ViewModels;

namespace ZenEditor.Tests
{
    public sealed class MaterialAssetTests : IDisposable
    {
        private readonly string _path = Path.Combine(
            Path.GetTempPath(),
            "ZenMaterial_" + Guid.NewGuid().ToString("N") + ".znasset");

        [Fact]
        public void CaptureCompileResult_RaisesPropertyChanged_ForAutoDirty()
        {
            // AssetManager は asset.PropertyChanged を購読して自動 dirty にする(統一設計)。
            // Graph/Compiled が通知プロパティでないと、ノード編集(=毎回新インスタンス再代入)が
            // dirty にならない回帰を防ぐ。
            var asset = new MaterialAsset();
            int changed = 0;
            asset.PropertyChanged += (_, _) => changed++;

            asset.CaptureCompileResult(
                new ZenEditor.Material.Model.MaterialGraph(),
                new ZenEditor.Material.Compiler.SlangCompileResult(),
                hasErrors: false);

            Assert.True(changed >= 2); // Graph と Compiled の両方が発火
        }

        [Fact]
        public void GraphDocument_RoundTripsNodesConnectionsAndDefaults()
        {
            MaterialGraph graph = CreateParameterizedGraph();

            MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();
            SlangCompileResult result = new SlangMaterialCompiler().Compile(restored);

            var scalar = restored.Nodes.OfType<ScalarParameterNode>().Single();
            Assert.Equal("Roughness", scalar.ParameterName);
            Assert.Equal(0.35f, scalar.Value);
            Assert.Contains("surface.roughness = params.p0;", result.Source);
            Assert.Single(result.Parameters);
            Assert.Equal("Roughness", result.Parameters[0].Name);
        }

        [Fact]
        public void ViewModelCompile_UpdatesMaterialAssetGraphAndArtifact()
        {
            MaterialGraph graph = CreateParameterizedGraph();
            var asset = new MaterialAsset();

            _ = new MaterialGraphViewModel(graph, validator: null, undo: null, asset: asset)
            {
                // required(注入漏れをコンパイル時に検出する設計)。テストはサービス無しを明示。
                AssetEditor = new ZenEditor.DetailPanel.AssetReferencePropertyEditor(null, null, null, null, null, null),
            };

            Assert.NotEmpty(asset.Graph.Nodes);
            Assert.Contains("public struct GeneratedMaterial : IMaterial", asset.Compiled.Source);
            // フィールド名は宣言順の連番(表示名から独立)。表示名は生成ソースに現れない。
            Assert.Contains("surface.roughness = params.p0;", asset.Compiled.Source);
            Assert.DoesNotContain("Roughness", asset.Compiled.Source);
            MaterialParameterLayout parameter = Assert.Single(asset.Compiled.Parameters);
            Assert.Equal("Roughness", parameter.Name);
            Assert.Equal(MaterialValueType.Float1, parameter.Type);
            Assert.Equal(0.35f, parameter.DefaultValue);
            Assert.False(asset.Compiled.HasErrors);
        }

        [Fact]
        public void AssetSerializer_RoundTripsMaterialGraphAndCompileArtifact()
        {
            MaterialGraph graph = CreateParameterizedGraph();
            SlangCompileResult result = new SlangMaterialCompiler().Compile(graph);
            var asset = new MaterialAsset();
            asset.CaptureCompileResult(graph, result, hasErrors: false);

            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            var serializer = new AssetSerializer(types);
            File.WriteAllBytes(_path, serializer.Write(asset, AssetId.New(), editorMetadata: null));

            MaterialAsset loaded = Assert.IsType<MaterialAsset>(serializer.Read(_path));
            Assert.Contains("GeneratedMaterial", loaded.Compiled.Source);
            Assert.Equal("GeneratedMaterial", loaded.Compiled.MaterialTypeName);
            Assert.Equal("GeneratedMaterialParams", loaded.Compiled.ParameterTypeName);
            Assert.Single(loaded.Compiled.Parameters);

            SlangCompileResult restored = new SlangMaterialCompiler().Compile(loaded.ToGraph());
            Assert.Contains("surface.roughness = params.p0;", restored.Source);
            Assert.Single(restored.Parameters);
        }

        [Fact]
        public void GraphDocument_RoundTripsTextureReference()
        {
            var graph = new MaterialGraph();
            AssetId texId = AssetId.New();
            var tex = new TextureSampleNode
            {
                ParameterName = "Albedo",
                Texture = new AssetId<Texture2DAsset>(texId),
                SamplerOverride = TextureSamplerOverride.Clamp,
            };
            graph.Add(tex);
            graph.Connect(tex.Outputs.Single(o => o.Name == "RGB"), graph.Output.BaseColor);

            MaterialGraph restored = MaterialGraphDocument.FromGraph(graph).ToGraph();

            var restoredTex = restored.Nodes.OfType<TextureSampleNode>().Single();
            Assert.Equal("Albedo", restoredTex.ParameterName);
            Assert.Equal(texId, restoredTex.Texture.Value); // AssetId 参照が往復で保たれる
            Assert.Equal(TextureSamplerOverride.Clamp, restoredTex.SamplerOverride); // [ZnProperty] enum も往復

            SlangCompileResult result = new SlangMaterialCompiler().Compile(restored);
            MaterialTextureBindingLayout binding = Assert.Single(
                MaterialCompileArtifact.FromResult(result, hasErrors: false).Textures);
            Assert.Equal("Albedo", binding.Name);
            Assert.Equal(texId, binding.Texture); // artifact にも参照が残る(後段 cook 用)
        }

        private static MaterialGraph CreateParameterizedGraph()
        {
            var graph = new MaterialGraph();
            var parameter = new ScalarParameterNode
            {
                ParameterName = "Roughness",
                Value = 0.35f,
                EditorX = 96,
                EditorY = 120,
            };
            graph.Add(parameter);
            graph.Connect(parameter.Outputs[0], graph.Output.Roughness);
            graph.Output.Alpha.DefaultValue = 0.75f;
            return graph;
        }

        public void Dispose()
        {
            try { File.Delete(_path); } catch { }
        }
    }
}
