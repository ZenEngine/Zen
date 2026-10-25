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
using ZenEditor.Operations.Hosting;
using ZenEditor.Core.Services;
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
        private readonly SingleThreadSynchronizationContext _ui = new("LevelSetTestMain");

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
            _ui.Dispose();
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

        private void WriteLevel(LevelAsset level, string? editorMetadata = null) => File.WriteAllBytes(RealPath, _serializer.Write(level, _levelId, editorMetadata));

        private ComponentInstance ReadBackLight()
        {
            var level = (LevelAsset)_serializer.Read(RealPath)!;
            LevelPersistence.Hydrate(level, _factory);
            return level.Entities.Single().Components.Single();
        }

        private static double Float(StructValue values, string name) => ((ScalarValue)values.Field(name)!).AsDouble();

        private Stack NewStack() => new(_mount, _serializer, _factory, OperationHosts.Headless);

        /// <summary>zen.exe と同じ組み立て: ContentDatabase(索引)→ AssetManager → SceneService(開いているレベル)→ LevelEditing。メインスレッド役の上で作る。</summary>
        private sealed class Stack : IDisposable
        {
            public ContentDatabase Content { get; }
            public AssetManager Assets { get; }
            public UndoRedoHistory Undo { get; } = new();
            public SceneService Scene { get; }
            public LevelEditing Editing { get; }

            public Stack(IContentMount mount, AssetSerializer serializer, EntityFactory? factory, string hostName)
            {
                Content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
                Content.ScanAsync().GetAwaiter().GetResult();
                var sessions = new AssetSessionRegistry();
                Assets = new AssetManager(serializer, Content, mount, Content, sessions);
                Scene = new SceneService(Assets, Undo, sessions, factory);
                Editing = new LevelEditing(Scene, Assets, Content, mount, new AssetEditGuard(Assets, sessions, new AssetEditLocks()),
                    new SelectionService(Undo), new OperationHostName(hostName));
            }

            public void Dispose() => Content.Dispose();
        }

        /// <summary>メインスレッド役の専用スレッドで走らせる(Undo の履歴・AssetManager の持ち主。await の継続も同じスレッドへ戻る)。</summary>
        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });


        // ===== zen.exe(ファイル)=====

        [Fact]
        public Task Headless_PatchesOnlyTheGivenFields_AndSaves() => OnUi(async () =>
        {
            LevelSetResponse response = await new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent",
                Values = """{ "_rotation": { "_x": 0.5 }, "_mobility": "Movable" }""",
            }, _context);

            Assert.True(response.Applied);
            Assert.True(response.Saved);
            Assert.True(response.OpenInEditor); // 文書は常にエディタコアが開いたもの(zen.exe でも)
            Assert.Equal(OperationHosts.Headless, response.Host);
            Assert.Equal(new[] { "_rotation._x", "_mobility" }, response.Change.Affected.Single().Fields.Keys);

            ComponentInstance light = ReadBackLight();
            var rotation = (StructValue)light.Values.Field("_rotation")!;
            Assert.Equal(0.5, Float(rotation, "_x"), 5);
            Assert.Equal(0.2, Float(rotation, "_y"), 5); // 書かなかったサブフィールドは今の値のまま
            Assert.Equal(0.9, Float(rotation, "_w"), 5);
            Assert.Equal(3.0, Float(light.Values, "_intensity"), 5); // 書かなかったフィールドも
            Assert.Equal(2L, ((EnumValue)light.Values.Field("_mobility")!).Underlying);
        });

        [Fact]
        public Task DryRun_ReportsTheChange_WithoutWriting() => OnUi(async () =>
        {
            byte[] before = File.ReadAllBytes(RealPath);

            LevelSetResponse response = await new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "10", Values = """{ "_intensity": 8 }""", DryRun = true,
            }, _context);

            Assert.False(response.Applied);
            Assert.True(response.Change.WouldChange);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        });

        [Fact]
        public Task ValidationErrors_ChangeNothing_AndListEveryProblem() => OnUi(async () =>
        {
            byte[] before = File.ReadAllBytes(RealPath);

            OperationException error = await Assert.ThrowsAsync<OperationException>(() => new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent",
                Values = """{ "_intensty": 8, "_castShadows": 1, "_rotation": { "_q": 0 } }""",
            }, _context));

            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            Assert.Contains("_intensty: unknown field", error.Message);
            Assert.Contains("_castShadows: expected true/false", error.Message);
            Assert.Contains("_rotation._q: unknown field", error.Message);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        });

        [Fact]
        public Task AmbiguousComponentType_IsRejected_ButTheIdWorks() => OnUi(async () =>
        {
            WriteLevel(BuildLevel(lightCount: 2));

            OperationException error = await Assert.ThrowsAsync<OperationException>(() => new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_intensity": 8 }""",
            }, _context));
            Assert.Contains("pass the component id", error.Message);

            LevelSetResponse response = await new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "11", Values = """{ "_intensity": 8 }""",
            }, _context);
            Assert.Equal(11, response.Component);
        });

        [Fact]
        public Task MissingEntityOrLevel_IsAnArgumentError() => OnUi(async () =>
        {
            OperationException noEntity = await Assert.ThrowsAsync<OperationException>(() => new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 99, Component = "LightComponent", Values = "{}",
            }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, noEntity.ExitCode);

            OperationException noLevel = await Assert.ThrowsAsync<OperationException>(() => new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = "/Game/Nope", Entity = 7, Component = "LightComponent", Values = "{}",
            }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, noLevel.ExitCode);
        });

        // ===== エディタで開いている文書(同じ入口。開いていれば開き直さない)=====

        [Fact]
        public Task OpenDocument_IsEditedLikeTheGui_OneUndoStep_ThroughChanged() => OnUi(async () =>
        {
            WriteLevel(BuildLevel(lightCount: 1));
            using Stack stack = NewStack();
            Assert.True(await stack.Scene.OpenSceneAsync(_levelId)); // GUI が開いている状態
            EntityDocument document = stack.Scene.ActiveDocument!;
            var batches = new List<SceneChangeBatch>();
            document.Changed += batches.Add;

            LevelSetResponse response = await new LevelSetHandler(stack.Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_intensity": 8 }""", NoSave = true,
            }, _context);

            ComponentInstance light = ((LevelAsset)document.Asset).Entities.Single().Components.Single();
            Assert.True(response.OpenInEditor);
            Assert.False(response.Saved);
            Assert.Equal(8.0, Float(light.Values, "_intensity"), 5);
            Assert.True(document.IsDirty);
            Assert.IsType<SetComponentValuesChange>(Assert.Single(Assert.Single(batches).Changes));
            Assert.Equal(3.0, Float(ReadBackLight().Values, "_intensity"), 5); // 保存していないのでファイルは元のまま

            stack.Undo.Undo();
            Assert.Equal(3.0, Float(light.Values, "_intensity"), 5);
        });

        // 開いていないレベルへの op は、そのレベルを開いてから(切り替えてから)当てる。開いているレベルに未保存の変更があれば拒否する。
        [Fact]
        public Task UnopenedLevel_IsOpenedFirst_AndADirtyOpenLevelRefusesTheSwitch() => OnUi(async () =>
        {
            WriteLevel(BuildLevel(lightCount: 1));
            using Stack stack = NewStack();
            Assert.Null(stack.Scene.ActiveDocument);
            LevelEdit edit = await stack.Editing.OpenAsync(LevelPath);
            Assert.True(edit.SwitchedLevel);
            Assert.Same(stack.Scene.ActiveDocument, edit.Document);

            LevelEdit again = await stack.Editing.OpenAsync(LevelPath);
            Assert.False(again.SwitchedLevel); // 既に開いている
            Assert.Same(edit.Document, again.Document);

            // 別のレベルを作り、開いているレベルを dirty にしてから開こうとする
            var other = new LevelAsset { Name = "L_Other" };
            AssetId otherId = AssetId.New();
            string otherPath = Path.Combine(_dir, "L_Other.znasset");
            File.WriteAllBytes(otherPath, _serializer.Write(other, otherId, editorMetadata: null));
            stack.Content.ApplyCreated(otherPath); // 2 回目の ScanAsync は何もしない(初回のみ)。Watcher 待ちにしない
            edit.Document.Session.MarkDirty();
            OperationException refused = await Assert.ThrowsAsync<OperationException>(() => stack.Editing.OpenAsync("/Game/L_Other"));
            Assert.Contains("unsaved changes", refused.Message);
            Assert.Same(edit.Document, stack.Scene.ActiveDocument); // 切り替えていない

            edit.Document.Session.MarkSaved();
            LevelEdit switched = await stack.Editing.OpenAsync("/Game/L_Other");
            Assert.True(switched.SwitchedLevel);
            Assert.Equal(otherId, stack.Scene.ActiveSceneId);
        });

        /// <summary>読み込みを待つ間に GUI が今のレベルを編集した、を再現する ISceneService(Prepare の中で今の文書を dirty にする)。</summary>
        private sealed class DirtyWhileLoadingScenes(EntityDocument current, AssetId currentId, IUndoRedo undo) : ISceneService
        {
            public int Activations;
            public EntityDocument? Prepared;
            public LevelAsset? ActiveScene => (LevelAsset)current.Asset;
            public EntityDocument? ActiveDocument => current;
            public AssetId ActiveSceneId => currentId;
            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default) => throw new NotSupportedException();
            public Task<EntityDocument?> PrepareSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
            {
                current.Session.MarkDirty(); // 読み込みを待つ間の GUI の編集
                Prepared = new EntityDocument(new LevelAsset { Name = "B" }, undo);
                return Task.FromResult<EntityDocument?>(Prepared);
            }
            public void ActivateScene(EntityDocument document, AssetId scene) => Activations++;
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName) => Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }

        // 最初の検査を通ったあと、読み込みを待つ間に今のレベルが dirty になっても、差し替えの直前の再検査で拒否する(未保存の変更を捨てない)。
        [Fact]
        public Task DirtyDuringLoad_RefusesTheSwitch_BeforeActivating() => OnUi(async () =>
        {
            WriteLevel(BuildLevel(lightCount: 1));
            using Stack stack = NewStack();
            var current = new EntityDocument(BuildLevel(lightCount: 1), stack.Undo);
            var scenes = new DirtyWhileLoadingScenes(current, AssetId.New(), stack.Undo);
            var sessions = new AssetSessionRegistry();
            var editing = new LevelEditing(scenes, stack.Assets, stack.Content, _mount, new AssetEditGuard(stack.Assets, sessions, new AssetEditLocks()),
                new SelectionService(stack.Undo), new OperationHostName(OperationHosts.Editor));

            OperationException refused = await Assert.ThrowsAsync<OperationException>(() => editing.OpenAsync(LevelPath));
            Assert.Contains("unsaved changes", refused.Message);
            Assert.Equal(0, scenes.Activations); // 差し替えていない
            // 組んだが捨てた文書 B は同じ Undo で登録されていた。捨てないと FindForUndo(新しい方が勝つ)が B を返し、
            // 今のレベル A の参照ピッカーが B の候補を出す。
            Assert.NotNull(scenes.Prepared);
            Assert.Same(current, EntityDocument.FindForUndo(stack.Undo));
        });

        // 開いていない同じレベルへの op が並行する(読む op は直列化されない)と、両方が読み込んでから文書を組む。アセットはキャッシュで
        // 共有なので、2 つ目が組み直すと 1 つ目(開いて編集済みかもしれない)の派生個体を剥がして作り直す。2 つ目は開いている文書に合流する。
        [Fact]
        public Task ConcurrentOpensOfTheSameLevel_ShareTheOpenDocument() => OnUi(async () =>
        {
            WriteLevel(BuildLevel(lightCount: 1));
            using Stack stack = NewStack();
            Task<LevelEdit> first = stack.Editing.OpenAsync(LevelPath);
            Task<LevelEdit> second = stack.Editing.OpenAsync(LevelPath);
            LevelEdit a = await first;
            LevelEdit b = await second;

            Assert.Same(a.Document, b.Document);
            Assert.Same(a.Document, stack.Scene.ActiveDocument);
            Assert.True(a.SwitchedLevel ^ b.SwitchedLevel); // 読み込みの合流の続きはどちらが先に走ってもよい。開いたのは 1 回だけ
            Assert.True(a.Document.Index.TryGetEntity(new EntityId(7), out Entity indexed));
            Assert.Same(indexed, ((LevelAsset)a.Document.Asset).Entities.Single()); // 索引と木が一致したまま
        });

        // 保存はファイルのヘッダの編集用メタ(取り込みの記録など)を引き継ぐ(文書のセッションはメタを持たない)。
        [Fact]
        public Task Save_KeepsTheHeaderEditorMetadata() => OnUi(async () =>
        {
            const string metadata = """{"import":{"source":"L_Test.fbx"}}""";
            WriteLevel(BuildLevel(lightCount: 1), metadata);

            LevelSetResponse response = await new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
            {
                Level = LevelPath, Entity = 7, Component = "LightComponent", Values = """{ "_intensity": 8 }""",
            }, _context);

            Assert.True(response.Saved);
            Assert.True(AssetFile.TryReadHeader(RealPath, out AssetFileHeader header));
            Assert.Equal(metadata, header.EditorMetadata);
            Assert.Equal(8.0, Float(ReadBackLight().Values, "_intensity"), 5);
        });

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
            OperationException error = await Assert.ThrowsAsync<OperationException>(() => new LevelSetHandler(NewStack().Editing, _registry).HandleAsync(new LevelSetRequest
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
