using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Text.Json.Nodes;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Primitives;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>level.set</c>(Docs/Design/SceneEditModel.md §4)と、その値の検査 <see cref="PropertyValuePatch"/>。
    /// ハンドラは 1 本で、zen.exe(ファイル)とエディタ(開いている文書)の違いは確定の窓口だけ。
    /// </summary>
    public sealed class LevelSetOperationTests : IDisposable
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"Quaternion", "category":"record", "fields":[
            { "name":"_x", "kind":"Float" }, { "name":"_y", "kind":"Float" }, { "name":"_z", "kind":"Float" }, { "name":"_w", "kind":"Float" } ] },
          { "name":"Mobility", "category":"enum", "values":[ { "name":"Static", "value":0 }, { "name":"Movable", "value":2 } ] },
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"LightComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[
            { "name":"_intensity", "kind":"Float" },
            { "name":"_castShadows", "kind":"Bool" },
            { "name":"_rotation", "kind":"Struct", "type":"Quaternion" },
            { "name":"_mobility", "kind":"Enum", "type":"Mobility" },
            { "name":"_cascades", "kind":"Vector", "element":{ "kind":"Float" } },
            { "name":"_mesh", "kind":"ResourceRef", "resourceTypeId":123 },
            { "name":"_seed", "kind":"Int64" },
            { "name":"_lod", "kind":"UInt8" },
            { "name":"_bias", "kind":"Int32" },
            { "name":"_layers", "kind":"Vector", "element":{ "kind":"UInt16" } },
            { "name":"_mask", "kind":"UInt64", "default":12297829382473034410 } ] }
        ] }
        """;

        private const string LevelPath = "/Game/L_Test";
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenLevelSet_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);
        private readonly AssetId _levelId = AssetId.New();

        public LevelSetOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            _serializer = new AssetSerializer(types);
            _factory = new EntityFactory(_registry);
            WriteLevel(BuildLevel(lightCount: 1));
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }

        private string RealPath => Path.Combine(_dir, "L_Test.znasset");

        private LevelAsset BuildLevel(int lightCount)
        {
            var level = new LevelAsset { Name = "L_Test" };
            level.BindSchema(_registry);
            var entity = new Entity("Sun") { Id = new EntityId(7) };
            for (int i = 0; i < lightCount; i++)
            {
                ComponentInstance light = _factory.CreateComponent("LightComponent")!;
                light.Id = new ComponentId((ulong)(10 + i));
                light.Values.Fields["_intensity"] = new ScalarValue(3.0f);
                var rotation = new StructValue();
                rotation.Fields["_x"] = new ScalarValue(0.1f);
                rotation.Fields["_y"] = new ScalarValue(0.2f);
                rotation.Fields["_z"] = new ScalarValue(0.3f);
                rotation.Fields["_w"] = new ScalarValue(0.9f);
                light.Values.Fields["_rotation"] = rotation;
                entity.AddComponent(light);
            }
            level.Entities.Add(entity);
            return level;
        }

        private void WriteLevel(LevelAsset level) => File.WriteAllBytes(RealPath, _serializer.Write(level, _levelId, editorMetadata: null));

        private ComponentInstance ReadBackLight()
        {
            var level = (LevelAsset)_serializer.Read(RealPath)!;
            EntityAssetPersistence.Hydrate(level, _factory);
            return level.Entities.Single().Components.Single();
        }

        private static double Float(StructValue values, string name) => ((ScalarValue)values.Field(name)!).AsDouble();

        private LevelSetHandler Handler() => new(new HeadlessEntityAssetEditHost(_mount, _serializer, _factory), _registry);

        // ===== zen.exe(ファイル)=====

        [Fact]
        public async Task Headless_PatchesOnlyTheGivenFields_AndSaves()
        {
            LevelSetResponse response = await Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent",
                Values = """{ "_rotation": { "_x": 0.5 }, "_mobility": "Movable" }""",
            }, _context);

            Assert.True(response.Applied);
            Assert.True(response.Saved);
            Assert.False(response.OpenInEditor);
            Assert.Equal(OperationHosts.Headless, response.Host);
            Assert.Equal(new[] { "_rotation._x", "_mobility" }, response.Change.Affected.Single().Fields.Keys);

            ComponentInstance light = ReadBackLight();
            var rotation = (StructValue)light.Values.Field("_rotation")!;
            Assert.Equal(0.5, Float(rotation, "_x"), 5);
            Assert.Equal(0.2, Float(rotation, "_y"), 5); // 書かなかったサブフィールドは今の値のまま
            Assert.Equal(0.9, Float(rotation, "_w"), 5);
            Assert.Equal(3.0, Float(light.Values, "_intensity"), 5); // 書かなかったフィールドも
            Assert.Equal(2L, ((EnumValue)light.Values.Field("_mobility")!).Underlying);
        }

        [Fact]
        public async Task DryRun_ReportsTheChange_WithoutWriting()
        {
            byte[] before = File.ReadAllBytes(RealPath);

            LevelSetResponse response = await Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "10", Values = """{ "_intensity": 8 }""", DryRun = true,
            }, _context);

            Assert.False(response.Applied);
            Assert.True(response.Change.WouldChange);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        }

        [Fact]
        public async Task ValidationErrors_ChangeNothing_AndListEveryProblem()
        {
            byte[] before = File.ReadAllBytes(RealPath);

            OperationException error = await Assert.ThrowsAsync<OperationException>(() => Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent",
                Values = """{ "_intensty": 8, "_castShadows": 1, "_rotation": { "_q": 0 } }""",
            }, _context));

            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            Assert.Contains("_intensty: unknown field", error.Message);
            Assert.Contains("_castShadows: expected true/false", error.Message);
            Assert.Contains("_rotation._q: unknown field", error.Message);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        }

        [Fact]
        public async Task AmbiguousComponentType_IsRejected_ButTheIdWorks()
        {
            WriteLevel(BuildLevel(lightCount: 2));

            OperationException error = await Assert.ThrowsAsync<OperationException>(() => Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_intensity": 8 }""",
            }, _context));
            Assert.Contains("pass the component id", error.Message);

            LevelSetResponse response = await Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "11", Values = """{ "_intensity": 8 }""",
            }, _context);
            Assert.Equal(11, response.Component);
        }

        [Fact]
        public async Task MissingEntityOrLevel_IsAnArgumentError()
        {
            OperationException noEntity = await Assert.ThrowsAsync<OperationException>(() => Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 99, Component = "LightComponent", Values = "{}",
            }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, noEntity.ExitCode);

            OperationException noLevel = await Assert.ThrowsAsync<OperationException>(() => Handler().HandleAsync(new LevelSetRequest
            {
                Level = "/Game/Nope", Entity = 7, Component = "LightComponent", Values = "{}",
            }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, noLevel.ExitCode);
        }

        // ===== エディタで開いている文書(同じハンドラ・窓口だけ違う)=====

        private sealed class OpenDocumentHost(EntityDocument document) : IEntityAssetEditHost
        {
            public int Saves;

            public string Name => OperationHosts.Editor;

            public Task<EntityAssetEdit> OpenAsync(string levelPath, CancellationToken cancellation = default) =>
                Task.FromResult<EntityAssetEdit>(new Edit(document, levelPath, this));

            public Task<EntityAssetView> ReadAsync(string levelPath, CancellationToken cancellation = default) =>
                Task.FromResult(new EntityAssetView(document, levelPath, IsOpenInEditor: true, HasUnloadedExtensions: false));

            private sealed class Edit(EntityDocument document, string path, OpenDocumentHost owner) : EntityAssetEdit(document, path)
            {
                public override bool IsOpenInEditor => true;

                public override Task<bool> CommitAsync(bool save, CancellationToken cancellation = default)
                {
                    if (save)
                    {
                        owner.Saves++;
                    }
                    return Task.FromResult(save);
                }
            }
        }

        [Fact]
        public async Task OpenDocument_IsEditedLikeTheGui_OneUndoStep_ThroughChanged()
        {
            LevelAsset level = BuildLevel(lightCount: 1);
            var history = new UndoRedoHistory();
            var document = new EntityDocument(level, history);
            var batches = new List<SceneChangeBatch>();
            document.Changed += batches.Add;
            var host = new OpenDocumentHost(document);

            LevelSetResponse response = await new LevelSetHandler(host, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_intensity": 8 }""", NoSave = true,
            }, _context);

            ComponentInstance light = level.Entities.Single().Components.Single();
            Assert.True(response.OpenInEditor);
            Assert.False(response.Saved);
            Assert.Equal(0, host.Saves);
            Assert.Equal(8.0, Float(light.Values, "_intensity"), 5);
            Assert.True(document.IsDirty);
            Assert.IsType<SetComponentValuesChange>(Assert.Single(Assert.Single(batches).Changes));

            history.Undo();
            Assert.Equal(3.0, Float(light.Values, "_intensity"), 5);
        }

        // ===== PropertyValuePatch =====

        private (StructValue Values, PropertyValuePatch.Result Result) Patch(string json)
        {
            ZnClass cls = _registry.FindClass("LightComponent")!;
            StructValue values = DefaultValues.ForClass(_registry, cls);
            return (values, PropertyValuePatch.Apply(_registry, _registry.GetAllFields(cls), values, (JsonObject)JsonNode.Parse(json)!));
        }

        [Fact]
        public void Patch_AcceptsEnumNamesAndMemberNumbers_RejectsOthers()
        {
            Assert.True(Patch("""{ "_mobility": "Movable" }""").Result.Validated);
            Assert.True(Patch("""{ "_mobility": 2 }""").Result.Validated);
            Assert.Contains(Patch("""{ "_mobility": 5 }""").Result.Errors, e => e.Contains("not a member"));
            Assert.Contains(Patch("""{ "_mobility": "Fast" }""").Result.Errors, e => e.Contains("not a member"));
        }

        [Fact]
        public void Patch_ReplacesArrays_AndChecksEachElement()
        {
            (StructValue values, PropertyValuePatch.Result ok) = Patch("""{ "_cascades": [1, 2.5, 4] }""");
            Assert.True(ok.Validated);
            Assert.Equal(new[] { 1.0, 2.5, 4.0 }, ((ArrayValue)values.Field("_cascades")!).Items.Select(i => ((ScalarValue)i).AsDouble()));

            Assert.Contains(Patch("""{ "_cascades": [1, "x"] }""").Result.Errors, e => e.StartsWith("_cascades[1]:"));
        }

        [Fact]
        public void Patch_RejectsNullsAndBadAssetIds_AndAllowsClearingAReference()
        {
            Assert.Contains(Patch("""{ "_intensity": null }""").Result.Errors, e => e.Contains("null is not allowed"));
            Assert.Contains(Patch("""{ "_mesh": "SM_Rock" }""").Result.Errors, e => e.Contains("GUID"));
            Assert.True(Patch("""{ "_mesh": "8aa75da1-d30b-458e-b88e-4441156a4f98" }""").Result.Validated);
            Assert.True(Patch("""{ "_mesh": "" }""").Result.Validated);
        }

        [Fact]
        public void Patch_KeepsLargeIntegersExact_AndRejectsNonIntegersAndOutOfRangeFloats()
        {
            // double を経由すると 12345678901234567 は ...568 に丸まっていた(シード値などが黙って変わる)。
            (StructValue values, PropertyValuePatch.Result exact) = Patch("""{ "_seed": 12345678901234567 }""");
            Assert.True(exact.Validated);
            Assert.Equal(12345678901234567L, ((ScalarValue)values.Field("_seed")!).AsInt());
            Assert.True(Patch("""{ "_seed": 1.0 }""").Result.Validated); // 整数値の字面は受ける
            Assert.Contains(Patch("""{ "_seed": 1.5 }""").Result.Errors, e => e.Contains("expected an integer"));
            Assert.Contains(Patch("""{ "_seed": 9223372036854775808 }""").Result.Errors, e => e.Contains("expected an integer"));
            // float に入らない値は ∞ にせず弾く。
            Assert.Contains(Patch("""{ "_intensity": 1e39 }""").Result.Errors, e => e.Contains("out of the float range"));
        }

        [Fact]
        public void Patch_RejectsIntegersOutsideTheFieldWidth()
        {
            // ランタイムは long の下位バイトだけ写す = UInt8 に 300 は 44、-1 は 255 に化ける。schema の幅で弾く。
            Assert.True(Patch("""{ "_lod": 255, "_bias": -2147483648 }""").Result.Validated);
            Assert.Contains(Patch("""{ "_lod": 300 }""").Result.Errors, e => e.Contains("out of the UInt8 range (0..255)"));
            Assert.Contains(Patch("""{ "_lod": -1 }""").Result.Errors, e => e.Contains("out of the UInt8 range"));
            Assert.Contains(Patch("""{ "_bias": 2147483648 }""").Result.Errors, e => e.Contains("out of the Int32 range"));
            Assert.Contains(Patch("""{ "_layers": [1, 70000] }""").Result.Errors, e => e.StartsWith("_layers[1]:") && e.Contains("UInt16"));
            // UInt64 は long のビットパターン(全 Block = 0xAAAA... は負数に見える)= 弾かない。
            Assert.True(Patch("""{ "_mask": -6148914691236517206 }""").Result.Validated);
        }

        [Fact]
        public void Patch_AcceptsUInt64LiteralsAboveLongMax_AsTheSameBitPattern()
        {
            // schema.json と C++ が出す符号なしの字面(全 Block など)。以前は double へ回って「expected an integer」で弾かれた。
            // 既定値(全 Block)と区別するため、適用の前に 0 を入れておき、適用の後の値まで見る。
            long Applied(string literal)
            {
                ZnClass cls = _registry.FindClass("LightComponent")!;
                StructValue values = DefaultValues.ForClass(_registry, cls);
                values.Fields["_mask"] = new ScalarValue(0L);
                PropertyValuePatch.Result result = PropertyValuePatch.Apply(
                    _registry, _registry.GetAllFields(cls), values, (JsonObject)JsonNode.Parse($$"""{ "_mask": {{literal}} }""")!);
                Assert.True(result.Validated, string.Join("; ", result.Errors));
                return ((ScalarValue)values.Field("_mask")!).AsInt();
            }

            Assert.Equal(unchecked((long)0xAAAA_AAAA_AAAA_AAAAul), Applied("12297829382473034410"));
            Assert.Equal(long.MaxValue, Applied("9223372036854775807"));
            Assert.Equal(long.MinValue, Applied("9223372036854775808")); // long の最大 + 1 = 最上位ビットだけ
            Assert.Equal(-1L, Applied("18446744073709551615"));          // ulong の最大
            Assert.Contains(Patch("""{ "_mask": 18446744073709551616 }""").Result.Errors, e => e.Contains("expected an integer"));
            // 符号付きの Int64 は従来どおり long の範囲だけ。
            Assert.Contains(Patch("""{ "_seed": 12297829382473034410 }""").Result.Errors, e => e.Contains("expected an integer"));

            // 小数点・指数の表記でも、double を経由せずに同じ値で読む(#60。以前は long の上限の検査で弾かれた)。
            Assert.Equal(unchecked((long)0xAAAA_AAAA_AAAA_AAAAul), Applied("12297829382473034410.0"));
            Assert.Equal(unchecked((long)0xAAAA_AAAA_AAAA_AAAAul), Applied("1.2297829382473034410e19"));
            Assert.Contains(Patch("""{ "_mask": 12297829382473034410.5 }""").Result.Errors, e => e.Contains("expected an integer"));
        }

        [Fact]
        public void SchemaLoader_KeepsTheIntegerWidth()
        {
            ZnClass cls = _registry.FindClass("LightComponent")!;
            ZnTypeRef Type(string name) => _registry.GetAllFields(cls).Single(f => f.Name == name).Type;

            Assert.Equal((TypeKind.Int, IntegerType.UInt8), (Type("_lod").Kind, Type("_lod").IntegerType));
            Assert.True(Type("_lod").TryGetIntegerRange(out long min, out long max));
            Assert.Equal((0L, 255L), (min, max));
            Assert.Equal(IntegerType.UInt16, Type("_layers").Element!.IntegerType); // 配列の要素型にも載る
            Assert.False(Type("_seed").TryGetIntegerRange(out _, out _));           // Int64 = long 全域
        }

        [Fact]
        public void SchemaLoader_ReadsUInt64DefaultsAboveLongMax()
        {
            // 衝突の応答表の既定(全 Block)。long に入らないので以前は 0(全部無視)になり、CLI で作ったコライダーが何とも当たらなかった。
            StructValue values = DefaultValues.ForClass(_registry, _registry.FindClass("LightComponent")!);
            Assert.Equal(unchecked((long)0xAAAA_AAAA_AAAA_AAAAul), ((ScalarValue)values.Field("_mask")!).AsInt());
        }

        [Fact]
        public async Task DuplicateKeys_AreAnArgumentError()
        {
            OperationException error = await Assert.ThrowsAsync<OperationException>(() => Handler().HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_rotation": { "_x": 1, "_x": 2 } }""",
            }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
        }

        [Fact]
        public void Patch_ReportsOnlyFieldsWhoseValueChanged()
        {
            (_, PropertyValuePatch.Result result) = Patch("""{ "_castShadows": false, "_intensity": 2 }""");

            // 既定値と同じ値を書いた _castShadows は変更に数えない。
            Assert.Equal(new[] { "_intensity" }, result.Changes.Select(c => c.Path));
        }
    }
}
