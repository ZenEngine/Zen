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
using ZenEditor.Core.Services;
using ZenEditor.Material;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;
using ZenEditor.Prefab;
using ZenEditor.Primitives;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Config;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.ScriptData;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>assets.describe</c> / <c>assets.get</c>(全アセット型 + <c>object</c>)と <c>entity.describe</c>(Docs/Design/Operations.md §6f.4 段 2-c)。
    /// 読み口は zen.exe と同じ組み立て(<see cref="AssetReading"/>: レベルは ISceneService が開く文書、他は IAssetManager の共有実体)。
    /// </summary>
    public sealed class AssetReadingOperationTests : IDisposable
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "disallowMultiple":true,
            "fields":[ { "name":"_x", "kind":"Float" } ] },
          { "name":"ReflectionProbeComponent", "id":3, "category":"record", "super":"EntityComponent", "requires":["TransformComponent"],
            "fields":[ { "name":"_radius", "kind":"Float", "default":5.0 } ] },
          { "name":"ZenManaged.ScriptData", "id":10, "category":"record", "isClass":true, "constructible":false, "fields":[] },
          { "name":"Game.Stats", "id":11, "category":"record", "fields":[ { "name":"Power", "kind":"Int32", "default":3 } ] },
          { "name":"Game.WeaponDefinition", "id":12, "category":"record", "super":"ZenManaged.ScriptData", "constructible":true,
            "fields":[ { "name":"Ammo", "kind":"Int32", "default":100 },
                       { "name":"Label", "kind":"String", "default":"shooter" },
                       { "name":"Stats", "kind":"Struct", "type":"Game.Stats" } ] }
        ] }
        """;

        private const string LevelPath = "/Game/L_World";
        private const string PrefabPath = "/Game/P_Enemy";
        private const string DataPath = "/Game/D_Weapon";
        private const string TexturePath = "/Game/T_Albedo";

        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenAssetReading_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetTypeRegistry _types = new();
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);
        private readonly SingleThreadSynchronizationContext _ui = new("AssetReadingTestMain");

        // レベル: Root#1 [Transform c1] > Lamp#2 [Transform c1, Probe c2]; Sun#3 [Transform c1]。
        public AssetReadingOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(PrefabAsset), DisplayName = "Prefab" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(ScriptDataAsset), DisplayName = "Script Data" });
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(Texture2DAsset), DisplayName = "Texture2D" });
            _serializer = new AssetSerializer(_types);
            _factory = new EntityFactory(_registry);

            var level = new LevelAsset { Name = "L_World" };
            level.BindSchema(_registry);
            Entity root = Make("Root", 1);
            root.Children.Add(Make("Lamp", 2, "ReflectionProbeComponent"));
            level.Entities.Add(root);
            level.Entities.Add(Make("Sun", 3));
            Write("L_World", level);

            Write("P_Enemy", new PrefabAsset { Name = "P_Enemy" });

            ZnClass weapon = _registry.FindClass("Game.WeaponDefinition")!;
            StructValue values = DefaultValues.ForClass(_registry, weapon);
            values.Fields["Ammo"] = new ScalarValue(90L);
            Write("D_Weapon", new ScriptDataAsset { TypeName = "Game.WeaponDefinition", Values = ScriptDataTypes.Encode(_registry, weapon, values) });

            Write("T_Albedo", new Texture2DAsset { AlphaCoverageThreshold = 0.25, FlipGreenChannel = true });

            // Guid と CLR のアセット参照(AssetId / HardAssetId<T>)を持つ型。参照の型アダプタは Core(ContentModule)が登録するものと同じ。
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());
            _types.RegisterType(new AssetTypeDescriptor { Type = typeof(MaterialInstanceAsset), DisplayName = "Material Instance" });
            var instance = new MaterialInstanceAsset { Parent = ParentId, SubsurfaceProfile = new HardAssetId<SubsurfaceProfileAsset>(ProfileId) };
            instance.ScalarOverrides.Add(new MaterialScalarOverride { ParameterId = OverrideId, ParameterName = "Roughness", Value = 0.5f });
            Write("MI_Test", instance);
        }

        private const string InstancePath = "/Game/MI_Test";
        private static readonly AssetId ParentId = AssetId.New();
        private static readonly AssetId ProfileId = AssetId.New();
        private static readonly Guid OverrideId = Guid.NewGuid();

        private void Write(string name, Asset asset) =>
            File.WriteAllBytes(Path.Combine(_dir, name + ".znasset"), _serializer.Write(asset, AssetId.New(), editorMetadata: null));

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

        /// <summary>zen.exe と同じ組み立て(WorldQueryOperationTests と同じ + AssetReading)。</summary>
        private sealed class Stack : IDisposable
        {
            public ContentDatabase Content { get; }
            public AssetManager Assets { get; }
            public UndoRedoHistory Undo { get; } = new();
            public SceneService Scene { get; }
            public LevelEditing Levels { get; }
            public AssetReading Reading { get; }

            public Stack(IContentMount mount, AssetSerializer serializer, IAssetTypeRegistry types, EntityFactory? factory)
            {
                Content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
                Content.ScanAsync().GetAwaiter().GetResult();
                var sessions = new AssetSessionRegistry();
                Assets = new AssetManager(serializer, Content, mount, Content, sessions);
                Scene = new SceneService(Assets, Undo, sessions, factory);
                Levels = new LevelEditing(Scene, Assets, Content, mount, new AssetEditGuard(Assets, sessions, new AssetEditLocks()),
                    new SelectionService(Undo), new OperationHostName(OperationHosts.Headless));
                Reading = new AssetReading(mount, Assets, Content, types, Levels);
            }

            public void Dispose() => Content.Dispose();
        }

        private Stack NewStack() => new(_mount, _serializer, _types, _factory);

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        private static Task<AssetsDescribeResponse> DescribeAsync(Stack stack, TypeRegistry registry, string path, string? obj = null) =>
            new AssetsDescribeHandler(stack.Reading, registry).HandleAsync(new AssetsDescribeRequest { Path = path, Object = obj }, new OperationContext(CancellationToken.None));

        private static Task<AssetsGetResponse> GetAsync(Stack stack, TypeRegistry registry, string path, string? obj = null) =>
            new AssetsGetHandler(stack.Reading, registry).HandleAsync(new AssetsGetRequest { Path = path, Object = obj }, new OperationContext(CancellationToken.None));

        private static string Flat(EntityDescription e) =>
            $"{e.Object} {e.Name} {e.Path} {e.Parent} {e.Derived} [{string.Join(",", e.Children.Select(c => c.Object + c.Name))}] [{string.Join(",", e.Components.Select(c => c.Object + c.Type))}]";

        private static async Task<OperationException> ArgumentErrorAsync(Func<Task> action)
        {
            OperationException error = await Assert.ThrowsAsync<OperationException>(action);
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            return error;
        }

        [Fact]
        public Task ScriptData_BodyAndFieldPaths_FromTheSharedInstance() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsDescribeResponse body = await DescribeAsync(stack, _registry, DataPath);
            Assert.Equal((DataPath + ".znasset", "Script Data", "Game.WeaponDefinition", "", "asset"), (body.Path, body.Type, body.Class, body.Object, body.Kind));
            Assert.Null(body.Entity);
            var fields = body.Fields.ToDictionary(f => f.Name);
            Assert.Equal(90, fields["Ammo"].Value!.GetValue<long>());
            Assert.Equal(100, fields["Ammo"].Default!.GetValue<long>());
            Assert.Equal("shooter", fields["Label"].Value!.GetValue<string>()); // 値が無い項目は既定値
            Assert.StartsWith("struct:", fields["Stats"].Type);

            // 明示の形・省略形・構造体の中。
            AssetsDescribeResponse ammo = await DescribeAsync(stack, _registry, DataPath, "fields/Ammo");
            Assert.Equal(("fields/Ammo", "field"), (ammo.Object, ammo.Kind));
            Assert.Equal(90, Assert.Single(ammo.Fields).Value!.GetValue<long>());
            Assert.Equal("fields/Ammo", (await DescribeAsync(stack, _registry, DataPath, "Ammo")).Object);
            AssetsDescribeResponse power = await DescribeAsync(stack, _registry, DataPath, "Stats/Power");
            Assert.Equal("fields/Stats/Power", power.Object);
            Assert.Equal(("Power", "int", 3L), (power.Fields[0].Name, power.Fields[0].Type, power.Fields[0].Default!.GetValue<long>()));

            // get: 本体 = 全項目、フィールド = その値(JSON-RPC / CLI の `assets get <path> Ammo` と同じ)。
            JsonNode all = (await GetAsync(stack, _registry, DataPath)).Value!;
            Assert.Equal(90, all["Ammo"]!.GetValue<long>());
            Assert.Equal(3, all["Stats"]!["Power"]!.GetValue<long>());
            AssetsGetResponse one = await GetAsync(stack, _registry, DataPath, "Ammo");
            Assert.Equal(("fields/Ammo", 90L), (one.Object, one.Value!.GetValue<long>()));

            // 無い名前・エンティティの形(ScriptData に木は無い)。
            Assert.Contains("unknown field", (await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, DataPath, "Nope"))).Message);
            OperationException entity = await ArgumentErrorAsync(() => GetAsync(stack, _registry, DataPath, "e1"));
            Assert.Contains("has no entities", entity.Message);
            Assert.Contains("fields/<Field>", entity.Hint);

            // 共有実体を読む(ファイルを直接読まない): ロード済みの実体を書き換えると次の読みに見える。
            Assert.True(stack.Content.TryGetAsset(DataPath + ".znasset", out AssetRecord record));
            AssetHandle<ScriptDataAsset> handle = await stack.Assets.LoadAssetAsync<ScriptDataAsset>(record.AssetId);
            ScriptDataAsset live = stack.Assets.Get(handle);
            StructValue edited = ScriptDataTypes.Decode(_registry, _registry.FindClass("Game.WeaponDefinition")!, live.Values);
            edited.Fields["Ammo"] = new ScalarValue(7L);
            live.SetValues(ScriptDataTypes.Encode(_registry, _registry.FindClass("Game.WeaponDefinition")!, edited));
            Assert.Equal(7, (await GetAsync(stack, _registry, DataPath, "Ammo")).Value!.GetValue<long>());
        });

        [Fact]
        public Task ClrAsset_FieldsAreTheDetailsPanelSet() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsDescribeResponse body = await DescribeAsync(stack, _registry, TexturePath);
            Assert.Equal(("Texture2D", "Texture2DAsset", "asset"), (body.Type, body.Class, body.Kind));
            var fields = body.Fields.ToDictionary(f => f.Name);
            Assert.DoesNotContain("Name", fields.Keys);       // [Browsable(false)]
            Assert.DoesNotContain("SourceData", fields.Keys); // [Browsable(false)]
            Assert.Equal(("double", 0.25, 0.5, 0.0, 1.0),
                (fields["AlphaCoverageThreshold"].Type, fields["AlphaCoverageThreshold"].Value!.GetValue<double>(),
                 fields["AlphaCoverageThreshold"].Default!.GetValue<double>(), fields["AlphaCoverageThreshold"].Min, fields["AlphaCoverageThreshold"].Max)); // [Min]/[Max]
            Assert.True(fields["FlipGreenChannel"].Value!.GetValue<bool>());
            Assert.False(fields["FlipGreenChannel"].Default!.GetValue<bool>());
            Assert.Contains(nameof(TextureCompression.NormalMap), fields["Compression"].Choices!); // enum の候補
            Assert.Equal(8192, fields["MaxTextureSize"].Max);

            Assert.True((await GetAsync(stack, _registry, TexturePath, "FlipGreenChannel")).Value!.GetValue<bool>());
            Assert.Equal(0.25, (await GetAsync(stack, _registry, TexturePath)).Value!["AlphaCoverageThreshold"]!.GetValue<double>());

            // スキーマ(スクリプトの型)が無くても CLR のアセットは読める。
            Assert.Equal("Texture2D", (await DescribeAsync(stack, registry: null!, TexturePath)).Type);
            Assert.Contains("unknown field", (await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, TexturePath, "Root"))).Message); // 木が無いので語はフィールド
            Assert.Contains("has no entities", (await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, TexturePath, "names/Root"))).Message);
        });

        // Guid は文字列(メンバの無い構造体 `{}` にしない)、アセット参照は `asset:<参照先の型>`(無印の AssetId は `asset:*`)+ GUID 文字列。
        [Fact]
        public Task ClrAsset_GuidIsAString_AndAssetReferencesCarryTheTargetType() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            var fields = (await DescribeAsync(stack, _registry, InstancePath)).Fields.ToDictionary(f => f.Name);
            Assert.Equal(("asset:*", "*", ParentId.ToString()), (fields["Parent"].Type, fields["Parent"].AssetType, fields["Parent"].Value!.GetValue<string>()));
            Assert.Equal(("asset:" + typeof(SubsurfaceProfileAsset).FullName, typeof(SubsurfaceProfileAsset).FullName, ProfileId.ToString()),
                (fields["SubsurfaceProfile"].Type, fields["SubsurfaceProfile"].AssetType, fields["SubsurfaceProfile"].Value!.GetValue<string>()));

            AssetsDescribeResponse id = await DescribeAsync(stack, _registry, InstancePath, "ScalarOverrides[0]/ParameterId");
            Assert.Equal("fields/ScalarOverrides[0]/ParameterId", id.Object);
            Assert.Equal(("string", OverrideId.ToString()), (id.Fields[0].Type, id.Fields[0].Value!.GetValue<string>()));
            JsonNode overrides = (await GetAsync(stack, _registry, InstancePath, "ScalarOverrides")).Value!;
            Assert.Equal(OverrideId.ToString(), overrides[0]!["ParameterId"]!.GetValue<string>());
            Assert.Equal("Roughness", overrides[0]!["ParameterName"]!.GetValue<string>());
        });

        [Fact]
        public Task Level_BodyEntityComponentAndField() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            // 本体 = EntityAsset の詳細パネルの面(Name。Folders / Extensions / Persisted は [Browsable(false)])。レベルは開く(切り替える)。
            AssetsDescribeResponse body = await DescribeAsync(stack, _registry, LevelPath);
            Assert.Equal(("Level", "LevelAsset", "asset", true), (body.Type, body.Class, body.Kind, body.SwitchedLevel));
            Assert.Equal("L_World", Assert.Single(body.Fields).Value!.GetValue<string>());
            Assert.Equal("Name", body.Fields[0].Name);

            // エンティティ: 名前・経路・親・子・コンポーネント(= entity.describe)。
            AssetsDescribeResponse lamp = await DescribeAsync(stack, _registry, LevelPath, "e2");
            Assert.Equal(("e2", "entity", "Entity", false), (lamp.Object, lamp.Kind, lamp.Class, lamp.SwitchedLevel));
            Assert.Empty(lamp.Fields);
            EntityDescription e = lamp.Entity!;
            Assert.Equal(("Lamp", "Root/Lamp", 1L, false), (e.Name, e.Path, e.Parent, e.Derived));
            Assert.Empty(e.Children);
            Assert.Equal(new[] { "e2/c1", "e2/c2" }, e.Components.Select(c => c.Object));
            Assert.Equal("ReflectionProbeComponent", e.Components[1].Type);
            Assert.Equal(new[] { "e2" }, (await DescribeAsync(stack, _registry, LevelPath, "e1")).Entity!.Children.Select(c => c.Object));

            // コンポーネント(省略形の名前の経路 + 型名)と、そのフィールド。
            AssetsDescribeResponse probe = await DescribeAsync(stack, _registry, LevelPath, "Root/Lamp/ReflectionProbeComponent");
            Assert.Equal(("e2/c2", "component", "ReflectionProbeComponent"), (probe.Object, probe.Kind, probe.Class));
            Assert.Null(probe.Entity);
            Assert.Equal(("_radius", "float", 5.0), (probe.Fields[0].Name, probe.Fields[0].Type, probe.Fields[0].Default!.GetValue<double>()));
            AssetsDescribeResponse radius = await DescribeAsync(stack, _registry, LevelPath, "e2/c2/fields/_radius");
            Assert.Equal(("e2/c2/fields/_radius", "field"), (radius.Object, radius.Kind));
            Assert.Equal(5.0, Assert.Single(radius.Fields).Value!.GetValue<double>());

            // get: コンポーネント = world list-entities --components と同じ JSON、フィールド = その値、エンティティは値を持たない。
            JsonNode component = (await GetAsync(stack, _registry, LevelPath, "e2/c2")).Value!;
            ComponentInstance live = stack.Scene.ActiveDocument!.Index.TryGetEntity(new EntityId(2), out Entity entity) ? entity.Components[1] : throw new InvalidOperationException();
            Assert.True(JsonNode.DeepEquals(component, JsonNode.Parse(PropertyValueJson.Export(live.Values))), component.ToJsonString());
            Assert.Equal(5.0, (await GetAsync(stack, _registry, LevelPath, "e2/c2/fields/_radius")).Value!.GetValue<double>());
            OperationException noValues = await ArgumentErrorAsync(() => GetAsync(stack, _registry, LevelPath, "Root"));
            Assert.Contains("entity.describe", noValues.Hint);

            // 曖昧・無いものは ObjectPath の失敗がそのまま出る。
            Assert.Contains("not found", (await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, LevelPath, "e99"))).Message);
            Assert.Contains("unknown field", (await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, LevelPath, "e2/c2/fields/_nope"))).Message);
        });

        // Prefab の中は共有実体から組んだ文書の上で読む(段 3-b)。レベルのように「開く」ことはしない。
        [Fact]
        public Task Prefab_IsReadThroughTheSharedInstance_WithoutOpeningALevel() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            AssetsDescribeResponse body = await DescribeAsync(stack, _registry, PrefabPath);
            Assert.Equal(("Prefab", "PrefabAsset", "asset", false), (body.Type, body.Class, body.Kind, body.SwitchedLevel));
            Assert.Equal("P_Enemy", Assert.Single(body.Fields).Value!.GetValue<string>());
            Assert.Null(stack.Scene.ActiveDocument); // Prefab を読んでもレベルは開かない

            // この Prefab に個体は無い(文書はある)ので、ObjectPath の失敗がそのまま出る。
            OperationException inside = await ArgumentErrorAsync(() => DescribeAsync(stack, _registry, PrefabPath, "e1"));
            Assert.Contains("not found", inside.Message);
            Assert.Null(stack.Scene.ActiveDocument);
        });

        [Fact]
        public Task EntityDescribe_OmittedAssetIsTheOpenWorld_AndOnlyEntities() => OnUi(async () =>
        {
            using Stack stack = NewStack();
            var handler = new EntityDescribeHandler(stack.Levels, _factory);

            Assert.Contains("no World is open", (await ArgumentErrorAsync(() => handler.HandleAsync(new EntityDescribeRequest { Object = "Root" }, _context))).Message);

            EntityDescribeResponse opened = await handler.HandleAsync(new EntityDescribeRequest { Asset = LevelPath, Object = "Root/Lamp" }, _context);
            Assert.Equal((LevelPath + ".znasset", true, OperationHosts.Headless), (opened.Asset, opened.SwitchedLevel, opened.Host));
            Assert.Equal(("e2", "Lamp", "Root/Lamp", 1L), (opened.Entity.Object, opened.Entity.Name, opened.Entity.Path, opened.Entity.Parent));

            EntityDescribeResponse omitted = await handler.HandleAsync(new EntityDescribeRequest { Object = "e2" }, _context);
            Assert.Equal((opened.Asset, false), (omitted.Asset, omitted.SwitchedLevel));
            Assert.Equal(Flat(opened.Entity), Flat(omitted.Entity));

            // assets.describe のエンティティと同じ中身。
            Assert.Equal(Flat(omitted.Entity), Flat((await DescribeAsync(stack, _registry, LevelPath, "names/Root/Lamp")).Entity!));

            Assert.Contains("must name an entity", (await ArgumentErrorAsync(() => handler.HandleAsync(new EntityDescribeRequest { Object = "e2/c2" }, _context))).Message);
            Assert.Contains("object is required", (await ArgumentErrorAsync(() => handler.HandleAsync(new EntityDescribeRequest { Object = " " }, _context))).Message);
        });
    }
}
