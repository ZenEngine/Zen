using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Image;
using ZenEditor.Material;
using ZenEditor.Material.Model;
using ZenEditor.Material.Model.Nodes;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Primitives;

namespace ZenEditor.Tests
{
    /// <summary>
    /// material.create / material.instance / mesh.set-materials の headless ハンドラ。
    /// 取り込んだシーンのマテリアルを「マスター+インスタンス」へ組み替える流れを、エディタ無しで最後まで通せるかの門。
    /// </summary>
    public sealed class MaterialOperationsTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenMaterialOps_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly ContentDatabase _content;
        private readonly AssetSerializer _serializer;
        private readonly MaterialOperationFiles _files;
        private readonly OperationContext _context = new(CancellationToken.None);
        private AssetId _textureA;
        private AssetId _textureB;

        private const string MasterGraph = """
            {
              "output": { "BlendMode": "Masked", "TwoSided": true },
              "nodes": {
                "albedo": { "type": "TextureSample", "ParameterName": "BaseColor", "SamplerKind": "Color", "Texture": "/Game/Tex/T_A" },
                "spec":   { "type": "TextureSampleNode", "ParameterName": "Specular", "SamplerKind": "Linear" },
                "normal": { "type": "TextureSample", "ParameterName": "Normal", "SamplerKind": "Normal" },
                "emissiveScale": { "type": "ScalarParameter", "ParameterName": "EmissiveIntensity", "Value": 0 }
              },
              "links": {
                "Output.Base Color": "albedo.RGB",
                "Output.OpacityMask": "albedo.A",
                "Output.Roughness": "spec.G",
                "Output.Metallic": "spec.B",
                "Output.Normal": "normal.RGB"
              },
              "defaults": { "Output.Ambient Occlusion": 0.75 }
            }
            """;

        public MaterialOperationsTests()
        {
            Directory.CreateDirectory(Path.Combine(_root, "Tex"));
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _root } });
            _content = new ContentDatabase(_mount, new ManagedDirectoryEnumerator(), sync: null);
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialAsset), DisplayName = "Material" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialInstanceAsset), DisplayName = "Material Instance" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(StaticMeshAsset), DisplayName = "Static Mesh" });
            _serializer = new AssetSerializer(types);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(_serializer, _content, _mount, _content, sessions);
            var editing = new AssetEditing(_mount, assets, new AssetEditGuard(assets, sessions, new AssetEditLocks()),
                new AssetEditCommitter(assets, sessions, new UndoRedoHistory(), Array.Empty<IAssetEditObserver>()), new OperationHostName(OperationHosts.Headless));
            _files = new MaterialOperationFiles(_content, _mount, _content, types, _serializer, editing);
        }

        public void Dispose()
        {
            _content.Dispose();
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        private async Task SeedTexturesAsync()
        {
            _textureA = AssetId.New();
            _textureB = AssetId.New();
            File.WriteAllBytes(Path.Combine(_root, "Tex", "T_A.znasset"), _serializer.Write(new Texture2DAsset(), _textureA, null));
            File.WriteAllBytes(Path.Combine(_root, "Tex", "T_B.znasset"), _serializer.Write(new Texture2DAsset(), _textureB, null));
            await _content.ScanAsync();
        }

        private T Reload<T>(string virtualPath) where T : Asset
        {
            Assert.True(_mount.TryResolve(MaterialOperationFiles.Normalize(virtualPath), out string real));
            return Assert.IsType<T>(_serializer.Read(real));
        }

        private Task<MaterialCreateResponse> CreateMasterAsync(string path = "/Game/M/M_Master", bool replace = false) =>
            new MaterialCreateHandler(_files).HandleAsync(new MaterialCreateRequest { Path = path, Graph = MasterGraph, Replace = replace }, _context);

        [Fact]
        public void Catalog_ExposesMaterialOperations()
        {
            OperationCatalog catalog = OperationCatalog.From(typeof(OperationAttribute).Assembly);
            foreach (string name in new[] { "material.create", "material.instance", "mesh.set-materials" })
            {
                Assert.True(catalog.TryGet(name, out OperationDescriptor descriptor), name);
                Assert.False(descriptor.ReadOnly, name);
            }
        }

        [Fact]
        public async Task Create_BuildsTheDeclaredGraph()
        {
            await SeedTexturesAsync();
            MaterialCreateResponse response = await CreateMasterAsync();

            Assert.Equal("/Game/M/M_Master.znasset", response.AssetPath);
            Assert.Equal(4, response.Nodes);
            Assert.Equal(5, response.Links);
            MaterialGraph graph = Reload<MaterialAsset>(response.AssetPath).ToGraph();
            Assert.Equal(MaterialBlendMode.Masked, graph.Output.BlendMode);
            Assert.True(graph.Output.TwoSided);
            Assert.Equal(0.75f, graph.Output.AmbientOcclusion.DefaultValue);

            TextureSampleNode albedo = graph.Nodes.OfType<TextureSampleNode>().Single(n => n.ParameterName == "BaseColor");
            Assert.Equal(_textureA, albedo.Texture.Value);
            Assert.Equal(TextureSamplerKind.Color, albedo.SamplerKind);
            TextureSampleNode spec = graph.Nodes.OfType<TextureSampleNode>().Single(n => n.ParameterName == "Specular");
            Assert.Same(spec, graph.ConnectionTo(graph.Output.Roughness)!.From.Owner);
            Assert.Equal("G", graph.ConnectionTo(graph.Output.Roughness)!.From.Name);
            Assert.Equal("B", graph.ConnectionTo(graph.Output.Metallic)!.From.Name);
            Assert.Equal("A", graph.ConnectionTo(graph.Output.OpacityMask)!.From.Name);
        }

        [Fact]
        public async Task Create_RejectsMistakesAndWritesNothing()
        {
            await SeedTexturesAsync();
            const string bad = """
                {
                  "nodes": {
                    "a": { "type": "NoSuchNode" },
                    "b": { "type": "TextureSample", "Bogus": 1, "SamplerKind": "Sideways", "Texture": "/Game/Tex/Missing" }
                  },
                  "links": { "Output.Base Colour": "b.RGB", "Output.Roughness": "b.Q" }
                }
                """;
            var e = await Assert.ThrowsAsync<OperationException>(() => new MaterialCreateHandler(_files)
                .HandleAsync(new MaterialCreateRequest { Path = "/Game/M/M_Bad", Graph = bad }, _context));

            Assert.Equal(OperationExitCode.InvalidArguments, e.ExitCode);
            Assert.Contains("NoSuchNode", e.Message);
            Assert.Contains("Bogus", e.Message);
            Assert.Contains("Sideways", e.Message);
            Assert.Contains("/Game/Tex/Missing", e.Message);
            Assert.Contains("Base Colour", e.Message);
            Assert.Contains("'b.Q'", e.Message);
            Assert.False(_files.Exists("/Game/M/M_Bad"));
        }

        // 構造は正しいが型が合わないグラフ(3 成分の色 × 4 成分のベクトル)は、書く前に拒否する。以前は保存され、
        // そのマテリアルを使うレベルの cook で初めて失敗していた(UeSceneComparison_Findings.md F-016)。
        [Fact]
        public async Task Create_RejectsGraphThatDoesNotCompileAndWritesNothing()
        {
            await SeedTexturesAsync();
            const string mismatched = """
                {
                  "nodes": {
                    "albedo": { "type": "TextureSample", "ParameterName": "BaseColor", "SamplerKind": "Color", "Texture": "/Game/Tex/T_A" },
                    "tint":   { "type": "VectorParameter", "ParameterName": "Tint", "Value": [1, 0.5, 0.5, 1] },
                    "mul":    { "type": "Multiply" }
                  },
                  "links": { "mul.A": "albedo.RGB", "mul.B": "tint.RGBA", "Output.Base Color": "mul.Out" }
                }
                """;
            var e = await Assert.ThrowsAsync<OperationException>(() => new MaterialCreateHandler(_files)
                .HandleAsync(new MaterialCreateRequest { Path = "/Game/M/M_Mismatch", Graph = mismatched }, _context));

            Assert.Equal(OperationExitCode.InvalidArguments, e.ExitCode);
            Assert.Contains("does not compile", e.Message);
            Assert.Contains("Multiply", e.Message);
            Assert.False(_files.Exists("/Game/M/M_Mismatch"));

            // dry-run でも同じく拒否する(検証だけのはずが「通った」と返さない)
            await Assert.ThrowsAsync<OperationException>(() => new MaterialCreateHandler(_files)
                .HandleAsync(new MaterialCreateRequest { Path = "/Game/M/M_Mismatch", Graph = mismatched, DryRun = true }, _context));
        }

        [Fact]
        public async Task Create_RefusesToOverwriteUnlessReplace_AndReplaceKeepsTheId()
        {
            await SeedTexturesAsync();
            MaterialCreateResponse first = await CreateMasterAsync();
            await Assert.ThrowsAsync<OperationException>(() => CreateMasterAsync());

            MaterialCreateResponse second = await CreateMasterAsync(replace: true);
            Assert.True(second.Replaced);
            Assert.Equal(first.AssetId, second.AssetId);
        }

        [Fact]
        public async Task Instance_SetsOverridesByName_UpdatesAndRemoves()
        {
            await SeedTexturesAsync();
            await CreateMasterAsync();
            var handler = new MaterialInstanceHandler(_files);

            MaterialInstanceResponse created = await handler.HandleAsync(new MaterialInstanceRequest
            {
                Path = "/Game/M/MI_Wall",
                Parent = "/Game/M/M_Master",
                Textures = """{ "BaseColor": "/Game/Tex/T_B", "specular": "/Game/Tex/T_A" }""",
                Scalars = """{ "EmissiveIntensity": 4, "OpacityMaskClipValue": 0.5 }""",
            }, _context);
            Assert.True(created.Created);
            Assert.Equal("/Game/M/M_Master.znasset", created.Parent);
            Assert.Equal(4, created.Changes.Count);

            MaterialGraph master = Reload<MaterialAsset>("/Game/M/M_Master").ToGraph();
            Guid baseColorId = master.Nodes.OfType<TextureSampleNode>().Single(n => n.ParameterName == "BaseColor").ParameterId;
            MaterialInstanceAsset instance = Reload<MaterialInstanceAsset>("/Game/M/MI_Wall");
            Assert.Equal(_textureB, instance.TextureOverrides.Single(o => o.ParameterId == baseColorId).Texture.Value);
            Assert.Equal("Specular", instance.TextureOverrides.Single(o => o.ParameterId != baseColorId).ParameterName); // 正規の名前で残る
            Assert.Equal(0.5f, instance.ScalarOverrides.Single(o => o.ParameterId == MaterialParameterIds.OpacityMaskClipValueId).Value);

            // 2 回目: 親は省略可(既存を更新)。null で override を消す。
            MaterialInstanceResponse updated = await handler.HandleAsync(new MaterialInstanceRequest
            {
                Path = "/Game/M/MI_Wall",
                Textures = """{ "BaseColor": null }""",
                Scalars = """{ "EmissiveIntensity": 8 }""",
            }, _context);
            Assert.False(updated.Created);
            Assert.Equal(created.AssetId, updated.AssetId);
            instance = Reload<MaterialInstanceAsset>("/Game/M/MI_Wall");
            Assert.DoesNotContain(instance.TextureOverrides, o => o.ParameterId == baseColorId);
            Assert.Single(instance.TextureOverrides);
            Assert.Equal(8f, instance.ScalarOverrides.Single(o => o.ParameterName == "EmissiveIntensity").Value);
        }

        [Fact]
        public async Task Instance_UnknownParameterOrWrongType_FailsWithoutWriting()
        {
            await SeedTexturesAsync();
            await CreateMasterAsync();
            var handler = new MaterialInstanceHandler(_files);

            var unknown = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new MaterialInstanceRequest
            {
                Path = "/Game/M/MI_Bad",
                Parent = "/Game/M/M_Master",
                Textures = """{ "Albedo": "/Game/Tex/T_A" }""",
            }, _context));
            Assert.Contains("Albedo", unknown.Message);
            Assert.Contains("BaseColor", unknown.Message); // 候補を示す

            var notTexture = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new MaterialInstanceRequest
            {
                Path = "/Game/M/MI_Bad",
                Parent = "/Game/M/M_Master",
                Textures = """{ "BaseColor": "/Game/M/M_Master" }""",
            }, _context));
            Assert.Contains("not a Texture2DAsset", notTexture.Message);

            await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(
                new MaterialInstanceRequest { Path = "/Game/M/MI_Bad" }, _context)); // 新規なのに親が無い
            Assert.False(_files.Exists("/Game/M/MI_Bad"));
        }

        [Fact]
        public async Task TextureSet_ChangesCompression_AndKeepsThePixels()
        {
            byte[] pixels = Enumerable.Range(0, 16 * 16 * 4).Select(i => (byte)(i * 3)).ToArray();
            var texture = new Texture2DAsset
            {
                Compression = TextureCompression.BaseColor,
                SourceData = new TextureSourceData { Width = 16, Height = 16, Format = TextureSourceFormat.RGBA8, Pixels = new AssetBulkData(pixels) },
            };
            Directory.CreateDirectory(Path.Combine(_root, "Tex"));
            File.WriteAllBytes(Path.Combine(_root, "Tex", "T_Mask.znasset"), _serializer.Write(texture, AssetId.New(), null));
            await _content.ScanAsync();
            var handler = new TextureSetHandler(_files);

            TextureSetResponse response = await handler.HandleAsync(new TextureSetRequest
                { Path = "/Game/Tex/T_Mask", Values = """{ "compression": "PackedMask" }""" }, _context);
            Assert.Equal("BaseColor", response.Before["Compression"]);
            Assert.Equal("PackedMask", response.After["Compression"]);
            Texture2DAsset reloaded = Reload<Texture2DAsset>("/Game/Tex/T_Mask");
            Assert.Equal(TextureCompression.PackedMask, reloaded.Compression);
            Assert.Equal(pixels, reloaded.SourceData!.Pixels!.Load());

            var bad = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new TextureSetRequest
                { Path = "/Game/Tex/T_Mask", Values = """{ "Compression": "Sepia" }""" }, _context));
            Assert.Contains("Sepia", bad.Message);
            Assert.Equal(TextureCompression.PackedMask, Reload<Texture2DAsset>("/Game/Tex/T_Mask").Compression);
        }

        [Fact]
        public async Task SetMaterials_AssignsByNameOrIndex_AndKeepsTheGeometry()
        {
            await SeedTexturesAsync();
            await CreateMasterAsync();
            await new MaterialInstanceHandler(_files).HandleAsync(
                new MaterialInstanceRequest { Path = "/Game/M/MI_Wall", Parent = "/Game/M/M_Master" }, _context);

            byte[] geometry = Enumerable.Range(0, 4096).Select(i => (byte)(i * 7)).ToArray();
            var mesh = new StaticMeshAsset
            {
                Name = "Box",
                Materials = { new StaticMaterialSlot { ImportedName = "Wall" }, new StaticMaterialSlot { ImportedName = "Glass" } },
                Geometry = new AssetBulkData(geometry),
            };
            AssetId meshId = AssetId.New();
            File.WriteAllBytes(Path.Combine(_root, "SM_Box.znasset"), _serializer.Write(mesh, meshId, "{\"keep\":1}"));
            await _content.ScanAsync();

            var handler = new MeshSetMaterialsHandler(_files);
            MeshSetMaterialsResponse response = await handler.HandleAsync(new MeshSetMaterialsRequest
            {
                Mesh = "/Game/SM_Box",
                Slots = """{ "wall": "/Game/M/MI_Wall", "1": "/Game/M/M_Master" }""",
            }, _context);
            Assert.Equal(2, response.Changed);
            Assert.Equal("/Game/M/MI_Wall.znasset", response.Slots[0].Material);

            Assert.True(_mount.TryResolve("/Game/SM_Box.znasset", out string real));
            Assert.True(AssetFile.TryReadHeader(real, out AssetFileHeader header));
            Assert.Equal(meshId, header.AssetId);
            Assert.Equal("{\"keep\":1}", header.EditorMetadata);
            StaticMeshAsset reloaded = Reload<StaticMeshAsset>("/Game/SM_Box");
            Assert.True(_files.TryFind("/Game/M/MI_Wall", out AssetRecord instance));
            Assert.Equal(instance.AssetId, reloaded.Materials[0].Material.Value);
            Assert.Equal(geometry, reloaded.Geometry!.Load());
            Assert.Contains(header.Imports, i => i.Id == instance.AssetId); // 参照は ImportMap に載る(cook 閉包に入る)

            // テクスチャはマテリアルではない → 拒否。未知の slot も拒否。
            await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new MeshSetMaterialsRequest
                { Mesh = "/Game/SM_Box", Slots = """{ "Wall": "/Game/Tex/T_A" }""" }, _context));
            var unknownSlot = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new MeshSetMaterialsRequest
                { Mesh = "/Game/SM_Box", Slots = """{ "Roof": "/Game/M/M_Master" }""" }, _context));
            Assert.Contains("[1] Glass", unknownSlot.Message);
        }
    }
}
