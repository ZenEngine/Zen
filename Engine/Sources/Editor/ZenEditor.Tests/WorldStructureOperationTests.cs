using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// World / Entity の構造編集 5 本(<c>world.create-entity</c> / <c>entity.add-component</c> / <c>remove-component</c> / <c>set-parent</c> / <c>destroy</c>。
    /// Docs/Design/Operations.md §6f.4 段 3-b)。対象は <c>object</c>、<c>[asset]</c> 省略 = 開いている World。レベルは <see cref="ISceneService"/> の文書、
    /// Prefab は <see cref="IEntityDocumentRegistry"/> にあるタブの文書(無ければ共有実体から組んで保存)。
    /// </summary>
    public sealed class WorldStructureOperationTests : IDisposable
    {
        private const string Schema = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "disallowMultiple":true,
            "fields":[ { "name":"_x", "kind":"Float" } ] },
          { "name":"ReflectionProbeComponent", "id":3, "category":"record", "super":"EntityComponent", "requires":["TransformComponent"],
            "fields":[ { "name":"_radius", "kind":"Float" } ] },
          { "name":"TagComponent", "id":4, "category":"record", "super":"EntityComponent", "fields":[] }
        ] }
        """;

        private const string LevelPath = "/Game/L_World";
        private const string PrefabPath = "/Game/P_Lamp";

        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenWorldStruct_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);
        private readonly SingleThreadSynchronizationContext _ui = new("WorldStructTestMain");
        private readonly AssetId _prefabId = AssetId.New();

        // レベル: Root#1 [Transform c1] > Lamp#2 [Transform c1, Probe c2]。Prefab: Root#1 [Transform c1]。
        public WorldStructureOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(PrefabAsset), DisplayName = "Prefab" });
            _serializer = new AssetSerializer(types);
            _factory = new EntityFactory(_registry);

            var level = new LevelAsset { Name = "L_World" };
            level.BindSchema(_registry);
            Entity root = Make("Root", 1);
            root.Children.Add(Make("Lamp", 2, "ReflectionProbeComponent"));
            level.Entities.Add(root);
            Write("L_World", level, AssetId.New());

            var prefab = new PrefabAsset { Name = "P_Lamp" };
            prefab.BindSchema(_registry);
            prefab.Entities.Add(Make("Root", 1));
            Write("P_Lamp", prefab, _prefabId);
        }

        private void Write(string name, Asset asset, AssetId id) =>
            File.WriteAllBytes(Real(name), _serializer.Write(asset, id, editorMetadata: null));

        private string Real(string name) => Path.Combine(_dir, name + ".znasset");

        private T ReadBack<T>(string name) where T : EntityAsset
        {
            var asset = (T)_serializer.Read(Real(name))!;
            LevelPersistence.Hydrate(asset, _factory);
            return asset;
        }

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

        /// <summary>zen.exe と同じ組み立て(LevelStructureOperationTests + 文書の台帳 + セッションの台帳)。</summary>
        private sealed class Stack : IDisposable
        {
            public ContentDatabase Content { get; }
            public AssetManager Assets { get; }
            public UndoRedoHistory Undo { get; } = new();
            public SceneService Scene { get; }
            public EntityDocumentRegistry Documents { get; } = new();
            public LevelEditing Editing { get; }

            /// <param name="prefabs">エディタと同じ Prefab の拡張と更新の伝播(<see cref="PrefabInstanceService"/>)を載せる。</param>
            public Stack(IContentMount mount, AssetSerializer serializer, EntityFactory factory, bool prefabs = false)
            {
                Content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
                Content.ScanAsync().GetAwaiter().GetResult();
                var sessions = new AssetSessionRegistry();
                Assets = new AssetManager(serializer, Content, mount, Content, sessions);
                Scene = new SceneService(Assets, Undo, sessions, factory, extensions: null, tools: null, Documents);
                PrefabLevelExtension? extension = null;
                PrefabInstanceService? instances = null;
                if (prefabs)
                {
                    var source = new PrefabSource(Content, mount, serializer);
                    extension = new PrefabLevelExtension(source, factory);
                    instances = new PrefabInstanceService(Assets, Scene, extension, source);
                }
                Editing = new LevelEditing(Scene, Assets, Content, mount, new AssetEditGuard(Assets, sessions, new AssetEditLocks()),
                    new SelectionService(Undo), new OperationHostName(OperationHosts.Headless), sessions, Documents,
                    extension != null ? [extension] : null, factory, instances);
            }

            public void Dispose() => Content.Dispose();
        }

        private Stack NewStack(bool prefabs = false) => new(_mount, _serializer, _factory, prefabs);

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        private static IEnumerable<Entity> All(IEnumerable<Entity> roots) =>
            roots.SelectMany(e => new[] { e }.Concat(All(e.Children)));

        private Task<WorldStructureResponse> CreateAsync(Stack stack, string? asset, string name, string? parent, string[] components, bool noSave = false) =>
            new WorldCreateEntityHandler(stack.Editing, _factory).HandleAsync(
                new WorldCreateEntityRequest { Asset = asset, Name = name, Parent = parent, Components = components, NoSave = noSave }, _context);

        private static async Task<OperationException> ArgumentErrorAsync(Func<Task> action)
        {
            OperationException error = await Assert.ThrowsAsync<OperationException>(action);
            Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            return error;
        }

        [Fact]
        public Task Level_ObjectsNameTheTargets_AndAssetCanBeOmittedOnceOpen() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            WorldStructureResponse created = await CreateAsync(stack, LevelPath, "Probe", "Root", ["ReflectionProbeComponent"]);
            Assert.Equal(("create-entity", "e3", "Probe", "e1", true, true, true), (created.Action, created.Entity, created.EntityName, created.Parent, created.Applied, created.Saved, created.OpenInEditor));
            Assert.Equal(new[] { "TransformComponent", "ReflectionProbeComponent" }, created.Components.Select(c => c.Split('#')[0]));
            Assert.Equal(new[] { "e3" }, created.Entities);
            Assert.Equal(("entity", LevelPath + ".znasset", "e3", "e1"), (created.Change.Affected[0].Kind, created.Change.Affected[0].Asset, created.Change.Affected[0].Object, created.Change.Affected[0].Fields["parent"].After));
            Assert.Contains(All(ReadBack<LevelAsset>("L_World").Entities), e => e.Name == "Probe");
            Assert.Same(stack.Scene.ActiveDocument, stack.Documents.Find(stack.Scene.ActiveSceneId)); // 開いたレベルは台帳にも載る

            // [asset] 省略 = 開いている World(create-entity で開いた)。object は名前の経路でも id でも。
            WorldStructureResponse added = await new EntityAddComponentHandler(stack.Editing, _factory).HandleAsync(
                new EntityAddComponentRequest { Asset = null, Object = "Root/Probe", Type = "TagComponent" }, _context);
            Assert.Equal((LevelPath + ".znasset", "add-component", "e3"), (added.Asset, added.Action, added.Entity));
            Assert.Single(added.Components);
            WorldStructureResponse removed = await new EntityRemoveComponentHandler(stack.Editing, _factory).HandleAsync(
                new EntityRemoveComponentRequest { Asset = null, Object = "Root/Probe/ReflectionProbeComponent" }, _context);
            Assert.Equal(new[] { "ReflectionProbeComponent" }, removed.Components.Select(c => c.Split('#')[0]));
            Assert.Equal($"e3/c{removed.Components[0].Split('#')[1]}", removed.Change.Affected.Single().Object);
            Entity probe = All(ReadBack<LevelAsset>("L_World").Entities).Single(e => e.Name == "Probe");
            Assert.Equal(new[] { "TransformComponent", "TagComponent" }, probe.Components.Select(c => c.Type.Name));

            WorldStructureResponse moved = await new EntitySetParentHandler(stack.Editing, _factory).HandleAsync(
                new EntitySetParentRequest { Asset = null, Object = "e3", Parent = "Root/Lamp" }, _context);
            Assert.Equal(("set-parent", "e2", "e1", "e2"), (moved.Action, moved.Parent, moved.Change.Affected.Single().Fields["parent"].Before, moved.Change.Affected.Single().Fields["parent"].After));
            Assert.Contains(All(ReadBack<LevelAsset>("L_World").Entities).Single(e => e.Name == "Lamp").Children, e => e.Name == "Probe");
            WorldStructureResponse rooted = await new EntitySetParentHandler(stack.Editing, _factory).HandleAsync(
                new EntitySetParentRequest { Asset = LevelPath, Object = "e3" }, _context); // --parent なし = ルートへ
            Assert.Equal(string.Empty, rooted.Parent);
            Assert.Contains(ReadBack<LevelAsset>("L_World").Entities, e => e.Name == "Probe");

            WorldStructureResponse destroyed = await new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(
                new EntityDestroyRequest { Asset = null, Object = "Probe" }, _context);
            Assert.Equal("destroy", destroyed.Action);
            Assert.Equal(new[] { "e3" }, destroyed.Entities);
            Assert.DoesNotContain(All(ReadBack<LevelAsset>("L_World").Entities), e => e.Name == "Probe");

            // object の種類が合わない・無いものは引数エラーで何も変えない。
            Assert.Contains("must name an entity", (await ArgumentErrorAsync(() => new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(
                new EntityDestroyRequest { Object = "e1/c1" }, _context))).Message);
            Assert.Contains("is an entity", (await ArgumentErrorAsync(() => new EntityRemoveComponentHandler(stack.Editing, _factory).HandleAsync(
                new EntityRemoveComponentRequest { Object = "Root" }, _context))).Message);
            Assert.Contains("--parent must name an entity", (await ArgumentErrorAsync(() => CreateAsync(stack, null, "X", "Root/Lamp/TransformComponent", []))).Message);
            Assert.Contains("not found", (await ArgumentErrorAsync(() => new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(
                new EntityDestroyRequest { Object = "e99" }, _context))).Message);
            Assert.Equal(2, All(ReadBack<LevelAsset>("L_World").Entities).Count());
        });

        [Fact]
        public Task Prefab_NotOpenAnywhere_IsWrittenThroughTheSharedInstance_WithoutUndo() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            WorldStructureResponse created = await CreateAsync(stack, PrefabPath, "Bulb", "Root", []);
            Assert.Equal((PrefabPath + ".znasset", "e2", "e1", true, true, false), (created.Asset, created.Entity, created.Parent, created.Applied, created.Saved, created.OpenInEditor));
            Assert.Null(stack.Documents.Find(_prefabId)); // タブは開いていない(台帳に残さない)
            Assert.Null(stack.Scene.ActiveDocument); // レベルのように「開く」ことはしない
            PrefabAsset prefab = ReadBack<PrefabAsset>("P_Lamp");
            Assert.Equal("Bulb", prefab.Entities.Single().Children.Single().Name);

            // 2 回目(共有実体はロード済み・実体あり)も同じ経路で続きから書ける。
            LevelView beforeSave = await stack.Editing.ReadAsync(PrefabPath);
            WorldStructureResponse added = await new EntityAddComponentHandler(stack.Editing, _factory).HandleAsync(
                new EntityAddComponentRequest { Asset = PrefabPath, Object = "Root/Bulb", Type = "TagComponent" }, _context);
            Assert.Equal((true, false), (added.Saved, added.OpenInEditor));
            Assert.Contains(ReadBack<PrefabAsset>("P_Lamp").Entities.Single().Children.Single().Components, c => c.Type.Name == "TagComponent");

            // 保存した = ディスクが真実。共有実体から組んだ文書は捨てられ、次は組み直す。
            LevelView afterSave = await stack.Editing.ReadAsync(PrefabPath);
            Assert.False(afterSave.IsOpenInEditor);
            Assert.NotSame(beforeSave.Document, afterSave.Document);

            // 保存しない = 共有実体に変更が残り(次の op から見える)、ファイルは変わらない。文書は同じものを持ち回る(読むたびに作り直さない)。
            byte[] before = File.ReadAllBytes(Real("P_Lamp"));
            await new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(new EntityDestroyRequest { Asset = PrefabPath, Object = "Root/Bulb", NoSave = true }, _context);
            Assert.Equal(before, File.ReadAllBytes(Real("P_Lamp")));
            Assert.True(stack.Assets.IsDirty(_prefabId)); // セッションは登録しないが dirty は見える
            Assert.Same(afterSave.Document, (await stack.Editing.ReadAsync(PrefabPath)).Document);
            Assert.Contains("No child", (await ArgumentErrorAsync(() => new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(
                new EntityDestroyRequest { Asset = PrefabPath, Object = "Root/Bulb" }, _context))).Message);
        });

        [Fact]
        public Task Prefab_OpenInATab_EditsThatDocument_OneUndoStep_AndSavesOnlyWhenAsked() => OnUi(async () =>
        {
            using Stack stack = NewStack();
            // Prefab エディタのタブと同じ組み立て: 共有実体を Hydrate して、タブ専用の履歴で文書を組み、台帳に登録する。
            AssetHandle<PrefabAsset> handle = await stack.Assets.LoadAssetAsync<PrefabAsset>(_prefabId);
            Assert.True(stack.Assets.TryGet(handle, out PrefabAsset prefab));
            LevelPersistence.Hydrate(prefab, _factory);
            var tabUndo = new UndoRedoHistory();
            var tab = new EntityDocument(prefab, tabUndo);
            stack.Documents.Register(tab);

            WorldStructureResponse created = await CreateAsync(stack, PrefabPath, "Bulb", "Root", [], noSave: true);
            Assert.Equal((true, false, true), (created.Applied, created.Saved, created.OpenInEditor));
            Assert.True(tab.Index.TryGetEntity(new EntityId(2), out Entity bulb) && bulb.Name == "Bulb"); // タブの文書に当たった
            Assert.True(tab.IsDirty);
            Assert.Empty(ReadBack<PrefabAsset>("P_Lamp").Entities.Single().Children); // ファイルは変わっていない
            Assert.True(tabUndo.CanUndo);
            tabUndo.Undo(); // 1 段で戻る(タブの履歴)
            Assert.False(tab.Index.TryGetEntity(new EntityId(2), out _));
            Assert.False(stack.Undo.CanUndo); // 本体の履歴には積まれない

            WorldStructureResponse saved = await CreateAsync(stack, PrefabPath, "Bulb", "Root", []);
            Assert.Equal((true, true), (saved.Saved, saved.OpenInEditor));
            Assert.False(tab.IsDirty);
            Assert.Equal("Bulb", ReadBack<PrefabAsset>("P_Lamp").Entities.Single().Children.Single().Name);

            // タブを閉じた(台帳から外した)後は共有実体の経路に戻る。
            stack.Documents.Unregister(tab);
            WorldStructureResponse afterClose = await new EntityDestroyHandler(stack.Editing, _factory).HandleAsync(
                new EntityDestroyRequest { Asset = PrefabPath, Object = "Root/Bulb" }, _context);
            Assert.False(afterClose.OpenInEditor);
            Assert.Empty(ReadBack<PrefabAsset>("P_Lamp").Entities.Single().Children);
        });

        [Fact]
        public Task Prefab_TabOpenedAndClosedWithoutOps_RebuildsTheSharedDocument() => OnUi(async () =>
        {
            using Stack stack = NewStack();
            WorldStructureResponse first = await CreateAsync(stack, PrefabPath, "Bulb", "Root", [], noSave: true);
            Assert.False(first.OpenInEditor);
            EntityDocument shared = (await stack.Editing.ReadAsync(PrefabPath)).Document;

            // GUI でタブを開き、op を挟まずに編集して保存せずに閉じる(タブは同じ共有実体の上に組む)。
            AssetHandle<PrefabAsset> handle = await stack.Assets.LoadAssetAsync<PrefabAsset>(_prefabId);
            Assert.True(stack.Assets.TryGet(handle, out PrefabAsset prefab));
            LevelPersistence.Hydrate(prefab, _factory);
            var tab = new EntityDocument(prefab, new UndoRedoHistory());
            stack.Documents.Register(tab);
            EntityEdits.CreatePlan plan = EntityEdits.PlanCreate(tab, _factory, "Shade", [], new EntityId(1));
            EntityEdits.Apply(tab, plan.Changes, "Create Shade");
            stack.Documents.Unregister(tab);

            // 開いた時点で共有実体から組んだ文書は捨てられ、次の op はタブの編集を含む今の共有実体から組み直す(古い索引・採番を使わない)。
            LevelView after = await stack.Editing.ReadAsync(PrefabPath);
            Assert.NotSame(shared, after.Document);
            WorldStructureResponse next = await CreateAsync(stack, PrefabPath, "Cap", "Root/Shade", [], noSave: true);
            Assert.Equal("e4", next.Entity); // Bulb = e2・Shade = e3 の後(採番が巻き戻らない)
        });

        [Fact]
        public Task Prefab_SharedDocument_ReceivesSavesOfTheNestedPrefab() => OnUi(async () =>
        {
            // P_Outer: OuterRoot#10 の下に P_Lamp の配置(instance 5)。
            var outer = new PrefabAsset { Name = "P_Outer" };
            outer.BindSchema(_registry);
            outer.Entities.Add(Make("OuterRoot", 10));
            var nested = new PrefabInstanceRecord { InstanceId = 5, PrefabLow = _prefabId.Low, PrefabHigh = _prefabId.High, ParentEntityId = 10 };
            outer.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData { Instances = { nested } }),
            });
            Write("P_Outer", outer, AssetId.New());
            using Stack stack = NewStack(prefabs: true);

            LevelView before = await stack.Editing.ReadAsync("/Game/P_Outer");
            Entity placed = before.Document.Asset.Entities.Single().Children.Single();
            Assert.Equal("Root", placed.Name); // 配置した P_Lamp が展開されている
            Assert.Empty(placed.Children);

            // 中の Prefab を op で編集して保存すると、保持している外側の文書にも届く(組み直さずに同じ文書のまま)。
            await CreateAsync(stack, PrefabPath, "Bulb", "Root", []);
            LevelView after = await stack.Editing.ReadAsync("/Game/P_Outer");
            Assert.Same(before.Document, after.Document);
            Assert.Equal("Bulb", after.Document.Asset.Entities.Single().Children.Single().Children.Single().Name);
        });

        [Fact]
        public Task NoWorldOpen_OmittedAssetIsAnArgumentError_AndDryRunWritesNothing() => OnUi(async () =>
        {
            using Stack stack = NewStack();

            Assert.Contains("no World is open", (await ArgumentErrorAsync(() => CreateAsync(stack, null, "X", null, []))).Message);

            byte[] before = File.ReadAllBytes(Real("L_World"));
            WorldStructureResponse dry = await new WorldCreateEntityHandler(stack.Editing, _factory).HandleAsync(
                new WorldCreateEntityRequest { Asset = LevelPath, Name = "X", DryRun = true }, _context);
            Assert.Equal((false, false, true), (dry.Applied, dry.Saved, dry.Change.WouldChange));
            Assert.Equal(before, File.ReadAllBytes(Real("L_World")));
            Assert.Equal(2, All(stack.Scene.ActiveDocument!.Asset.Entities).Count());
        });
    }
}
