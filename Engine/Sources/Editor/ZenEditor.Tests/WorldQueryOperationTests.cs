using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;
using ZenEditor.Primitives;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>world.list-entities</c> / <c>world.find-entity</c>(Docs/Design/Operations.md §6f.4 段 2-b)。`[asset]` 省略 = 開いている World、
    /// `--entity` / `--in` は `object`、走査は旧 <c>level.entity.list</c> と共通。文書は zen.exe と同じ組み立て(ISceneService が開く)。
    /// </summary>
    public sealed class WorldQueryOperationTests : IDisposable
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

        // Root#1 > Lamp#2 [Probe] > Bulb#3 [Tag]; Root#1 > Sun#4 [Tag]; Sky#5(ルート)。全員 Transform 付き。
        private const string LevelPath = "/Game/L_World";
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenWorldQuery_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);
        private readonly SingleThreadSynchronizationContext _ui = new("WorldQueryTestMain");

        public WorldQueryOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            _serializer = new AssetSerializer(types);
            _factory = new EntityFactory(_registry);
            var level = new LevelAsset { Name = "L_World" };
            level.BindSchema(_registry);
            Entity root = Make("Root", 1);
            Entity lamp = Make("Lamp", 2, "ReflectionProbeComponent");
            lamp.Children.Add(Make("Bulb", 3, "TagComponent"));
            root.Children.Add(lamp);
            root.Children.Add(Make("Sun", 4, "TagComponent"));
            level.Entities.Add(root);
            level.Entities.Add(Make("Sky", 5));
            File.WriteAllBytes(RealPath, _serializer.Write(level, AssetId.New(), editorMetadata: null));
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

        private string RealPath => Path.Combine(_dir, "L_World.znasset");

        private Stack NewStack() => new(_mount, _serializer, _factory, OperationHosts.Headless);

        /// <summary>zen.exe と同じ組み立て(LevelStructureOperationTests と同じ)。</summary>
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

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        [Fact]
        public Task ListEntities_OmittedAsset_IsTheOpenWorld_OrAnArgumentError() => OnUi(async () =>
        {
            using Stack stack = NewStack();
            var handler = new WorldListEntitiesHandler(stack.Editing, _factory);

            OperationException none = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(new WorldListEntitiesRequest(), _context));
            Assert.Equal(OperationExitCode.InvalidArguments, none.ExitCode);
            Assert.Contains("no World is open", none.Message);
            Assert.Contains("virtual path", none.Hint);

            // パスを渡すと開く(切り替えた = SwitchedLevel)。
            WorldListEntitiesResponse opened = await handler.HandleAsync(new WorldListEntitiesRequest { Asset = LevelPath }, _context);
            Assert.True(opened.SwitchedLevel);
            Assert.Equal(LevelPath + ".znasset", opened.Asset); // 索引の形(assets.find と同じ)
            Assert.Equal(5, opened.EntityCount);
            Assert.Equal(new[] { "Root", "Lamp", "Bulb", "Sun", "Sky" }, opened.Entities.Select(e => e.Name)); // 深さ優先・兄弟順
            Assert.Equal(new[] { 0, 1, 2, 1, 0 }, opened.Entities.Select(e => e.Depth));
            Assert.Equal("Root/Lamp/Bulb", opened.Entities[2].Path);

            // 省略 = 開いている World(同じ文書。切り替えない)。応答の asset は索引から引いた仮想パス。
            WorldListEntitiesResponse open = await handler.HandleAsync(new WorldListEntitiesRequest(), _context);
            Assert.False(open.SwitchedLevel);
            Assert.Equal(opened.Asset, open.Asset);
            Assert.Equal(opened.Entities.Select(e => e.Id), open.Entities.Select(e => e.Id));
            Assert.Same(stack.Scene.ActiveDocument, (await stack.Editing.ReadAsync(null)).Document);
        });

        [Fact]
        public Task ListEntities_EntityIsAnObject_NamePathOrId_NotAComponent() => OnUi(async () =>
        {
            var handler = new WorldListEntitiesHandler(NewStack().Editing, _factory);

            WorldListEntitiesResponse byPath = await handler.HandleAsync(new WorldListEntitiesRequest { Asset = LevelPath, Entity = "Root/Lamp" }, _context);
            WorldListEntitiesResponse byId = await handler.HandleAsync(new WorldListEntitiesRequest { Asset = LevelPath, Entity = "e2", Components = true }, _context);
            Assert.Equal(new[] { "Lamp", "Bulb" }, byPath.Entities.Select(e => e.Name));
            Assert.Equal(new[] { "Root/Lamp", "Root/Lamp/Bulb" }, byPath.Entities.Select(e => e.Path)); // 起点の経路もルートから
            Assert.Equal((1L, 0), (byPath.Entities[0].Parent, byPath.Entities[0].Depth)); // 深さは起点から、親は本当の親
            Assert.Equal(byPath.Entities.Select(e => e.Id), byId.Entities.Select(e => e.Id));
            Assert.NotNull(byId.Entities[0].Components.Single(c => c.Type == "ReflectionProbeComponent").Values?["_radius"]);

            OperationException component = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new WorldListEntitiesRequest { Asset = LevelPath, Entity = "e2/c1" }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, component.ExitCode);
            Assert.Contains("--entity must name an entity", component.Message);
            OperationException missing = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new WorldListEntitiesRequest { Asset = LevelPath, Entity = "e99" }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, missing.ExitCode);
        });

        [Fact]
        public Task ListEntities_GivesTheSameEntriesAsLevelEntityList() => OnUi(async () =>
        {
            Stack stack = NewStack();
            WorldListEntitiesResponse world = await new WorldListEntitiesHandler(stack.Editing, _factory).HandleAsync(
                new WorldListEntitiesRequest { Asset = LevelPath, Type = "EntityComponent", Name = "u", Components = true, Depth = 2 }, _context);
            LevelEntityListResponse level = await new LevelEntityListHandler(stack.Editing, _factory).HandleAsync(
                new LevelEntityListRequest { Level = LevelPath, Type = "EntityComponent", Name = "u", Components = true, Depth = 2 }, _context);

            Assert.Equal(new[] { "Bulb", "Sun" }, world.Entities.Select(e => e.Name));
            Assert.True(world.Filtered && level.Filtered);
            Assert.Equal(level.EntityCount, world.EntityCount);
            Assert.Equal(Flatten(level.Entities), Flatten(world.Entities));

            static IEnumerable<string> Flatten(IEnumerable<LevelEntityEntry> entries) => entries.Select(e =>
                $"{e.Id}|{e.Name}|{e.Parent}|{e.Depth}|{e.Path}|{e.Derived}|" + string.Join(",", e.Components.Select(c => $"{c.Id}:{c.Type}:{c.Values?.ToJsonString()}")));
        });

        [Fact]
        public Task FindEntity_SubstringOrGlob_Type_Subtree_AndMax() => OnUi(async () =>
        {
            var handler = new WorldFindEntityHandler(NewStack().Editing, _factory);

            WorldFindEntityResponse substring = await handler.HandleAsync(new WorldFindEntityRequest { Asset = LevelPath, Query = "U" }, _context);
            Assert.Equal(new[] { "e3", "e4" }, substring.Entities.Select(e => e.Object)); // Bulb, Sun(大文字小文字を区別しない)
            Assert.Equal(new[] { "Root/Lamp/Bulb", "Root/Sun" }, substring.Entities.Select(e => e.Path));
            Assert.Equal(new[] { "TransformComponent", "TagComponent" }, substring.Entities[0].Components);
            Assert.Equal((2, false, LevelPath + ".znasset"), (substring.Total, substring.Truncated, substring.Asset));

            // glob は名前全体に一致(部分一致ではない)。
            WorldFindEntityResponse glob = await handler.HandleAsync(new WorldFindEntityRequest { Query = "s*" }, _context); // 開いている World
            Assert.Equal(new[] { "Sun", "Sky" }, glob.Entities.Select(e => e.Name));
            Assert.False(glob.SwitchedLevel);
            WorldFindEntityResponse one = await handler.HandleAsync(new WorldFindEntityRequest { Query = "?un" }, _context);
            Assert.Equal(new[] { "Sun" }, one.Entities.Select(e => e.Name));
            Assert.Empty((await handler.HandleAsync(new WorldFindEntityRequest { Query = "u*" }, _context)).Entities); // 先頭が u の名前は無い

            WorldFindEntityResponse typed = await handler.HandleAsync(new WorldFindEntityRequest { Query = "*", Type = "TagComponent" }, _context);
            Assert.Equal(new[] { "Bulb", "Sun" }, typed.Entities.Select(e => e.Name));
            WorldFindEntityResponse subtree = await handler.HandleAsync(new WorldFindEntityRequest { Query = "*", In = "Root/Lamp" }, _context);
            Assert.Equal(new[] { "Lamp", "Bulb" }, subtree.Entities.Select(e => e.Name));
            WorldFindEntityResponse capped = await handler.HandleAsync(new WorldFindEntityRequest { Query = "*", Max = 2 }, _context);
            Assert.Equal((5, true, 2), (capped.Total, capped.Truncated, capped.Entities.Count)); // total は打ち切った分も数える
            Assert.Contains("2 of 5 matches [truncated]", capped.Summary);
        });

        [Fact]
        public Task FindEntity_BadArguments() => OnUi(async () =>
        {
            var handler = new WorldFindEntityHandler(NewStack().Editing, _factory);
            byte[] before = File.ReadAllBytes(RealPath);
            foreach (WorldFindEntityRequest bad in new[]
            {
                new WorldFindEntityRequest { Asset = LevelPath, Query = " " },
                new WorldFindEntityRequest { Asset = LevelPath, Query = "*", Max = 0 },
                new WorldFindEntityRequest { Asset = LevelPath, Query = "*", Type = "NoSuch" },
                new WorldFindEntityRequest { Asset = LevelPath, Query = "*", In = "e2/c1" },
                new WorldFindEntityRequest { Asset = LevelPath, Query = "*", In = "Nowhere" },
            })
            {
                OperationException error = await Assert.ThrowsAsync<OperationException>(() => handler.HandleAsync(bad, _context));
                Assert.Equal(OperationExitCode.InvalidArguments, error.ExitCode);
            }
            Assert.Equal(5, (await handler.HandleAsync(new WorldFindEntityRequest { Query = "*" }, _context)).Total);
            Assert.Equal(before, File.ReadAllBytes(RealPath)); // 読むだけ
        });
    }
}
