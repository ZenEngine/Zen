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
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.ScriptData;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>assets.set</c>(全アセット型 + <c>object</c>。Docs/Design/Operations.md §6f.4 段 3-a)。書き口は zen.exe と同じ組み立て
    /// (<see cref="AssetWriting"/>: レベルは ISceneService が開く文書、他は AssetEditing の共有実体)。検証と変更の計算は
    /// <see cref="PropertyValuePatch"/> 1 つで、書き戻しだけが型ごと。<c>change.affected[]</c> は <c>{ kind, asset, object, fields }</c>。
    /// </summary>
    public sealed class AssetsSetOperationTests : IDisposable
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "disallowMultiple":true,
            "fields":[ { "name":"_x", "kind":"Float" } ] },
          { "name":"ReflectionProbeComponent", "id":3, "category":"record", "super":"EntityComponent", "requires":["TransformComponent"],
            "fields":[ { "name":"_radius", "kind":"Float", "default":5.0, "meta": { "ClampMin": "0" } } ] },
          { "name":"LinkComponent", "id":4, "category":"record", "super":"EntityComponent",
            "fields":[ { "name":"_target", "kind":"EntityRef" } ] },
          { "name":"ZenManaged.ScriptData", "id":10, "category":"record", "isClass":true, "constructible":false, "fields":[] },
          { "name":"Game.Stats", "id":11, "category":"record", "fields":[ { "name":"Power", "kind":"Int32", "default":3 } ] },
          { "name":"Game.WeaponDefinition", "id":12, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true,
            "fields":[ { "name":"Ammo", "kind":"Int32", "default":100 },
                       { "name":"Label", "kind":"String", "default":"shooter" },
                       { "name":"Stats", "kind":"Struct", "type":"Game.Stats" } ] }
        ] }
        """;

        private const string LevelPath = "/Game/L_World";
        private const string DataPath = "/Game/D_Weapon";
        private const string TexturePath = "/Game/T_Albedo";
        private const string InstancePath = "/Game/MI_Test";

        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenAssetsSet_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetTypeRegistry _types = new();
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);
        private readonly SingleThreadSynchronizationContext _ui = new("AssetsSetTestMain");
        private readonly AssetId _textureId = AssetId.New();

        // レベル: Root#1 [Transform c1] > Lamp#2 [Transform c1, Probe c2]; Sun#3 [Transform c1, Link c2]。
        public AssetsSetOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(ScriptDataAsset), DisplayName = "Script Data" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture2D" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialInstanceAsset), DisplayName = "Material Instance" });
            _serializer = new AssetSerializer(_types);
            _factory = new EntityFactory(_registry);
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());

            var level = new LevelAsset { Name = "L_World" };
            level.BindSchema(_registry);
            Entity root = Make("Root", 1);
            root.Children.Add(Make("Lamp", 2, "ReflectionProbeComponent"));
            level.Entities.Add(root);
            level.Entities.Add(Make("Sun", 3, "LinkComponent"));
            Write("L_World", level, AssetId.New());

            ZnClass weapon = _registry.FindClass("Game.WeaponDefinition")!;
            StructValue values = DefaultValues.ForClass(_registry, weapon);
            values.Fields["Ammo"] = new ScalarValue(90L);
            Write("D_Weapon", new ScriptDataAsset { TypeName = "Game.WeaponDefinition", Values = ScriptDataTypes.Encode(_registry, weapon, values) }, AssetId.New());
            Write("T_Albedo", new Texture2DAsset { AlphaCoverageThreshold = 0.25, FlipGreenChannel = true }, _textureId);
            Write("MI_Test", new MaterialInstanceAsset(), AssetId.New());
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(ClrValuesAsset), DisplayName = "Clr Values" });
            Write("V_Clr", new ClrValuesAsset { Count = 3, Tag = Guid.NewGuid() }, AssetId.New());
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(PrefabAsset), DisplayName = "Prefab" });
            var prefab = new PrefabAsset { Name = "P_Lamp" };
            prefab.BindSchema(_registry);
            prefab.Entities.Add(Make("Root", 1));
            Write("P_Lamp", prefab, AssetId.New());
        }

        /// <summary>CLR の幅付き整数と Guid(書き戻しの変換が拒む・黙って Empty にする型)と、多相の列(値から組み直せない型)。</summary>
        [AssetType("Test.ClrValues")]
        public sealed class ClrValuesAsset : Asset
        {
            [ZnProperty] public uint Count { get; set; }

            [ZnProperty] public Guid Tag { get; set; }

            [ZnProperty] public List<Note> Notes { get; set; } = new();

            [ZnProperty] public List<Layer> Layers { get; set; } = new();
        }

        public abstract class Note
        {
            public string Text { get; set; } = string.Empty;
        }

        /// <summary>値に出ない状態(<c>Id</c>)を持つ要素。作り直すと失われる。</summary>
        public sealed class Layer
        {
            public string Name { get; set; } = string.Empty;

            [System.ComponentModel.Browsable(false)] public Guid Id { get; set; }
        }

        private void Write(string name, Asset asset, AssetId id) =>
            File.WriteAllBytes(Real(name), _serializer.Write(asset, id, editorMetadata: null));

        private string Real(string name) => Path.Combine(_dir, name + ".znasset");

        private T ReadBack<T>(string name) where T : Asset => (T)_serializer.Read(Real(name))!;

        private Entity Make(string name, ulong id, params string[] extraComponents)
        {
            var entity = new Entity(name) { Id = new EntityId(id) };
            uint next = 1;
            foreach (string type in new[] { "TransformComponent" }.Concat(extraComponents))
            {
                ComponentInstance component = _factory.CreateComponent(type)!;
                component.Id = new ComponentId(next++);
                entity.AddComponent(component);
            }
            return entity;
        }

        public void Dispose()
        {
            _ui.Dispose();
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }

        /// <summary>zen.exe と同じ組み立て(AssetReadingOperationTests と同じ + AssetEditing / AssetWriting)。</summary>
        private sealed class Stack : IDisposable
        {
            public ContentDatabase Content { get; }
            public AssetManager Assets { get; }
            public UndoRedoHistory Undo { get; } = new();
            public SceneService Scene { get; }
            public AssetWriting Writing { get; }

            public Stack(IContentMount mount, AssetSerializer serializer, IAssetTypeRegistry types, EntityFactory? factory)
            {
                Content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
                Content.ScanAsync().GetAwaiter().GetResult();
                var sessions = new AssetSessionRegistry();
                Assets = new AssetManager(serializer, Content, mount, Content, sessions);
                Scene = new SceneService(Assets, Undo, sessions, factory);
                var guard = new AssetEditGuard(Assets, sessions, new AssetEditLocks());
                var host = new OperationHostName(OperationHosts.Headless);
                var levels = new LevelEditing(Scene, Assets, Content, mount, guard, new SelectionService(Undo), host, sessions, documents: null, extensions: null, factory);
                var editing = new AssetEditing(mount, Assets, guard, new AssetEditCommitter(Assets, sessions, Undo, Array.Empty<IAssetEditObserver>()), host);
                Writing = new AssetWriting(mount, Content, types, editing, levels);
            }

            public void Dispose() => Content.Dispose();
        }

        private Stack NewStack() => new(_mount, _serializer, _types, _factory);

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        private Task<AssetsSetResponse> SetAsync(Stack stack, string path, string? obj, string values, bool noSave = false, bool dryRun = false) =>
            new AssetsSetHandler(stack.Writing, _registry).HandleAsync(new AssetsSetRequest { Path = path, Object = obj, Values = values, NoSave = noSave, DryRun = dryRun }, _context);

        private static async Task<OperationException> ArgumentErrorAsync(Func<Task> action)
        {
            OperationException error = await Assert.ThrowsAsync<OperationException>(action);
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            return error;
        }

        private static (string Kind, string Asset, string Object, string Fields) Flat(OperationChange change) =>
            (change.Affected.Single().Kind, change.Affected.Single().Asset, change.Affected.Single().Object,
             string.Join(",", change.Affected.Single().Fields.Select(f => $"{f.Key}:{f.Value.Before}>{f.Value.After}")));

        private StructValue Weapon(ScriptDataAsset asset) => ScriptDataTypes.Decode(_registry, _registry.FindClass("Game.WeaponDefinition")!, asset.Values);

        [Fact]
        public Task ScriptData_PatchesNestedFields_AndOneFieldByPath_ThenSaves() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsSetResponse response = await SetAsync(stack, DataPath, null, """{ "Ammo": 50, "Stats": { "Power": 9 }, "Label": "shooter" }""");
            Assert.Equal((DataPath + ".znasset", ""), (response.Path, response.Object));
            Assert.True(response.Stages.Validated && response.Stages.Applied && response.Stages.Saved);
            // 値の無い Stats は既定値から始まる(before = 3)。同じ値の Label は変更に数えない。
            Assert.Equal(("asset", DataPath + ".znasset", "", "Ammo:90>50,Stats.Power:3>9"), Flat(response.Change!));
            StructValue saved = Weapon(ReadBack<ScriptDataAsset>("D_Weapon"));
            Assert.Equal(50, ((ScalarValue)saved.Field("Ammo")!).AsInt());
            Assert.Equal(9, ((ScalarValue)((StructValue)saved.Field("Stats")!).Field("Power")!).AsInt());

            // 1 項目(省略形の経路)はその値を受ける。応答の object は持ち主(本体 = 空)、項目は change の中。
            AssetsSetResponse one = await SetAsync(stack, DataPath, "Stats/Power", "11");
            Assert.Equal("", one.Object);
            Assert.Equal("Stats.Power:9>11", Flat(one.Change!).Fields);
            Assert.Equal(11, ((ScalarValue)((StructValue)Weapon(ReadBack<ScriptDataAsset>("D_Weapon")).Field("Stats")!).Field("Power")!).AsInt());

            // 1 つでも誤りがあれば何も変えない。
            OperationException invalid = await ArgumentErrorAsync(() => SetAsync(stack, DataPath, null, """{ "Ammo": 1, "Nope": 2 }"""));
            Assert.Contains("Nope: unknown field", invalid.Message);
            Assert.Equal(50, ((ScalarValue)Weapon(ReadBack<ScriptDataAsset>("D_Weapon")).Field("Ammo")!).AsInt());
            Assert.Contains("must be a JSON object", (await ArgumentErrorAsync(() => SetAsync(stack, DataPath, null, "5"))).Message);
        });

        [Fact]
        public Task ClrAsset_WritesOnlyTheGivenProperties_AndResolvesAssetPaths() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsSetResponse response = await SetAsync(stack, TexturePath, null, """{ "FlipGreenChannel": false, "AlphaCoverageThreshold": 0.75 }""");
            Assert.Equal(("asset", TexturePath + ".znasset", "", "FlipGreenChannel:true>false,AlphaCoverageThreshold:0.25>0.75"), Flat(response.Change!));
            Texture2DAsset texture = ReadBack<Texture2DAsset>("T_Albedo");
            Assert.False(texture.FlipGreenChannel);
            Assert.Equal(0.75, texture.AlphaCoverageThreshold);

            // [Min]/[Max] の範囲、[Browsable(false)] の項目、型違いは引数エラーで何も変えない(共有実体も)。
            Assert.Contains("above the maximum", (await ArgumentErrorAsync(() => SetAsync(stack, TexturePath, null, """{ "AlphaCoverageThreshold": 2 }"""))).Message);
            Assert.Contains("unknown field", (await ArgumentErrorAsync(() => SetAsync(stack, TexturePath, null, """{ "SourceData": 1 }"""))).Message);
            Assert.Contains("expected true/false", (await ArgumentErrorAsync(() => SetAsync(stack, TexturePath, null, """{ "FlipGreenChannel": "yes" }"""))).Message);
            Assert.Equal(0.75, ReadBack<Texture2DAsset>("T_Albedo").AlphaCoverageThreshold);
            AssetsSetResponse same = await SetAsync(stack, TexturePath, "AlphaCoverageThreshold", "0.75"); // 同じ値 = 変更なし(適用も保存もしない)
            Assert.Equal((false, false, false), (same.Change!.WouldChange, same.Stages.Applied, same.Stages.Saved));

            // アセット参照は GUID 文字列か {"path": …}(索引で解決)。
            AssetsSetResponse parent = await SetAsync(stack, InstancePath, null, """{ "Parent": { "path": "/Game/T_Albedo" } }""");
            Assert.Equal($"Parent:{AssetId.Empty}>{_textureId}", Flat(parent.Change!).Fields);
            Assert.Equal(_textureId, ReadBack<MaterialInstanceAsset>("MI_Test").Parent);
            Assert.Contains("no asset at '/Game/Nope'", (await ArgumentErrorAsync(() => SetAsync(stack, InstancePath, null, """{ "Parent": { "path": "/Game/Nope" } }"""))).Message);
            Assert.Contains("expected an asset id", (await ArgumentErrorAsync(() => SetAsync(stack, InstancePath, null, """{ "Parent": { "id": 1 } }"""))).Message);
            // 不正な GUID 文字列は検証で止める(書き戻しが黙って Empty にしてしまうため)。
            Assert.Contains("expected an asset id", (await ArgumentErrorAsync(() => SetAsync(stack, InstancePath, null, """{ "Parent": "not-a-guid" }"""))).Message);
            Assert.Equal(_textureId, ReadBack<MaterialInstanceAsset>("MI_Test").Parent);

            // 幅付きの整数(uint)の範囲外と Guid の形は検証で止める(書き戻しの変換で落とさない)。
            ClrValuesAsset values = ReadBack<ClrValuesAsset>("V_Clr");
            Assert.Contains("out of the UInt32 range", (await ArgumentErrorAsync(() => SetAsync(stack, "/Game/V_Clr", null, """{ "Count": -1 }"""))).Message);
            Assert.Contains("expected a GUID string", (await ArgumentErrorAsync(() => SetAsync(stack, "/Game/V_Clr", null, """{ "Tag": "nope" }"""))).Message);
            Assert.Equal((3u, values.Tag), (ReadBack<ClrValuesAsset>("V_Clr").Count, ReadBack<ClrValuesAsset>("V_Clr").Tag));
            Guid tag = Guid.NewGuid();
            Assert.Equal($"Count:3>7,Tag:{values.Tag}>{tag}", Flat((await SetAsync(stack, "/Game/V_Clr", null, $$"""{ "Count": 7, "Tag": "{{tag}}" }""")).Change!).Fields);
            Assert.Equal((7u, tag), (ReadBack<ClrValuesAsset>("V_Clr").Count, ReadBack<ClrValuesAsset>("V_Clr").Tag));

            // Prefab のコンポーネント(どこにも開いていない)は共有実体から組んだ文書へ当てて保存する(段 3-b)。戻す相手がいないので undo は n/a。
            AssetsSetResponse prefab = await SetAsync(stack, "/Game/P_Lamp", "Root/TransformComponent", """{ "_x": 2 }""");
            Assert.Equal(("component", "/Game/P_Lamp.znasset", "e1/c1", "_x:0>2"), Flat(prefab.Change!));
            Assert.Equal(("n/a", "n/a", true), (prefab.Stages.Undo, prefab.Stages.ReloadedEditor, prefab.Stages.Saved));
            PrefabAsset lamp = ReadBack<PrefabAsset>("P_Lamp");
            LevelPersistence.Hydrate(lamp, _factory);
            Assert.Equal(2.0, ((ScalarValue)lamp.Entities[0].Components[0].Values.Field("_x")!).AsDouble());

            // 多相の列(宣言型が abstract)は値から組み直せない(適用は通っても Undo で落ちる)ので、書く前に拒む。
            Assert.Contains("Note is abstract", (await ArgumentErrorAsync(() => SetAsync(stack, "/Game/V_Clr", null, """{ "Notes": [] }"""))).Message);
            // 要素が値に出ない状態([Browsable(false)])を持つ列も同じ(作り直した要素でその状態が消え、Undo でも戻らない)。
            Assert.Contains("hidden from values (Id)", (await ArgumentErrorAsync(() => SetAsync(stack, "/Game/V_Clr", null, """{ "Layers": [ { "Name": "a" } ] }"""))).Message);
            Assert.Equal(7u, ReadBack<ClrValuesAsset>("V_Clr").Count);

            // Prefab の本体(Name)もレベルと同じく書けない(共有実体の経路に入るが、文書の Undo に乗らない)。
            Assert.Contains("cannot be set by assets.set", (await ArgumentErrorAsync(() => SetAsync(stack, "/Game/P_Lamp", null, """{ "Name": "X" }"""))).Message);
            Assert.Equal("P_Lamp", ReadBack<PrefabAsset>("P_Lamp").Name);
        });

        [Fact]
        public Task Level_ComponentIsEditedInTheOpenDocument_OneUndoStep_AndEntityReferences() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsSetResponse response = await SetAsync(stack, LevelPath, "Root/Lamp/ReflectionProbeComponent", """{ "_radius": 7 }""", noSave: true);
            EntityDocument document = stack.Scene.ActiveDocument!;
            Assert.Equal(("component", LevelPath + ".znasset", "e2/c2", "_radius:5>7"), Flat(response.Change!));
            Assert.Equal(("e2/c2", "entry", "live", false), (response.Object, response.Stages.Undo, response.Stages.ReloadedEditor, response.Stages.Saved));
            ComponentInstance probe = document.Index.TryGetEntity(new EntityId(2), out Entity lamp) ? lamp.Components[1] : throw new InvalidOperationException();
            Assert.Equal(7.0, ((ScalarValue)probe.Values.Field("_radius")!).AsDouble());
            Assert.True(document.IsDirty);
            Assert.Equal(5.0, RadiusOnDisk()); // 保存していない
            stack.Undo.Undo();
            Assert.Equal(5.0, ((ScalarValue)probe.Values.Field("_radius")!).AsDouble()); // 1 段で戻る

            // 1 項目の形(明示の経路)+ 保存。
            AssetsSetResponse one = await SetAsync(stack, LevelPath, "e2/c2/fields/_radius", "8");
            Assert.Equal(("e2/c2", "_radius:5>8", true), (one.Object, Flat(one.Change!).Fields, one.Stages.Saved));
            Assert.Equal(8.0, RadiusOnDisk());

            // エンティティ参照は文字列か {"id": n} / {"name": …}(この文書で解決)。
            Assert.Equal("_target:>2", Flat((await SetAsync(stack, LevelPath, "Sun/LinkComponent", """{ "_target": { "id": 2 } }""")).Change!).Fields);
            Assert.Equal("_target:2>1", Flat((await SetAsync(stack, LevelPath, "Sun/LinkComponent", """{ "_target": { "name": "Root" } }""")).Change!).Fields);
            Assert.Contains("no entity e99", (await ArgumentErrorAsync(() => SetAsync(stack, LevelPath, "Sun/LinkComponent", """{ "_target": { "id": 99 } }"""))).Message);
            Assert.Contains("no entity named 'Nope'", (await ArgumentErrorAsync(() => SetAsync(stack, LevelPath, "Sun/LinkComponent", """{ "_target": { "name": "Nope" } }"""))).Message);

            // 範囲(ClampMin)は検証で止まる。エンティティと本体は書けない(引数エラー)。
            Assert.Contains("below the minimum", (await ArgumentErrorAsync(() => SetAsync(stack, LevelPath, "e2/c2", """{ "_radius": -1 }"""))).Message);
            Assert.Contains("has no values of its own", (await ArgumentErrorAsync(() => SetAsync(stack, LevelPath, "e2", """{ "_radius": 1 }"""))).Message);
            Assert.Contains("cannot be set by assets.set", (await ArgumentErrorAsync(() => SetAsync(stack, LevelPath, null, """{ "Name": "X" }"""))).Message);
            Assert.Equal(8.0, RadiusOnDisk());

            double RadiusOnDisk()
            {
                LevelAsset level = ReadBack<LevelAsset>("L_World");
                LevelPersistence.Hydrate(level, _factory);
                return ((ScalarValue)level.Entities[0].Children[0].Components[1].Values.Field("_radius")!).AsDouble();
            }
        });

        // JSON では項目名(辞書の鍵)をそのまま出す(camelCase にしない)。読んだ鍵をそのまま assets set に入れ直せること。
        [Fact]
        public void ChangeJson_KeepsFieldNamesAsIs()
        {
            var change = new OperationChange(true, [new OperationChangeEntry("asset", "/Game/D", "",
                new Dictionary<string, OperationFieldChange> { ["LocalParticipants"] = new(1, 2), ["Stats.Power"] = new(3, 9) })]);
            JsonNode json = JsonNode.Parse(System.Text.Json.JsonSerializer.Serialize(change, OperationSchema.Json))!;
            JsonObject fields = (JsonObject)json["affected"]![0]!["fields"]!;
            Assert.Equal(new[] { "LocalParticipants", "Stats.Power" }, fields.Select(f => f.Key));
            Assert.Equal(2, fields["LocalParticipants"]!["after"]!.GetValue<int>());
            Assert.Equal("/Game/D", json["affected"]![0]!["asset"]!.GetValue<string>());
        }

        [Fact]
        public Task DryRun_ReportsTheChange_WithoutApplying() => OnUi(async () =>
        {
            using Stack stack = NewStack();
            byte[] before = File.ReadAllBytes(Real("D_Weapon"));

            AssetsSetResponse response = await SetAsync(stack, DataPath, null, """{ "Ammo": 1 }""", dryRun: true);

            Assert.True(response.Change!.WouldChange);
            Assert.Equal("Ammo:90>1", Flat(response.Change).Fields);
            Assert.False(response.Stages.Applied);
            Assert.Equal(before, File.ReadAllBytes(Real("D_Weapon")));
            Assert.Equal(90, ((ScalarValue)Weapon(ReadBack<ScriptDataAsset>("D_Weapon")).Field("Ammo")!).AsInt());
        });
    }
}
