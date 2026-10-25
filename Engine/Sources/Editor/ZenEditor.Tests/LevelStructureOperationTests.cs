using System;
using System.Collections.Generic;
using System.IO;
using System.Linq;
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
    /// レベルの構造編集 5 本(Docs/Design/SceneEditModel.md §5)。ハンドラは zen.exe とエディタで共通で、組み立て・検証は GUI と同じ
    /// <see cref="EntityEdits"/> / <see cref="EntityDocument.DeleteChangesFor"/>。ここではファイル(headless)と開いている文書の両方を確かめる。
    /// </summary>
    public sealed class LevelStructureOperationTests : IDisposable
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

        private const string LevelPath = "/Game/L_Struct";
        private readonly string _dir = Path.Combine(Path.GetTempPath(), "ZenLevelStruct_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly TypeRegistry _registry = ReflectionSchemaLoader.LoadFromJson(Schema);
        private readonly EntityFactory _factory;
        private readonly OperationContext _context = new(CancellationToken.None);

        public LevelStructureOperationTests()
        {
            Directory.CreateDirectory(_dir);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _dir } });
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(LevelAsset), DisplayName = "Level" });
            _serializer = new AssetSerializer(types);
            _factory = new EntityFactory(_registry);
            var level = new LevelAsset { Name = "L_Struct" };
            level.BindSchema(_registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = _factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            root.AddComponent(transform);
            level.Entities.Add(root);
            File.WriteAllBytes(RealPath, _serializer.Write(level, AssetId.New(), editorMetadata: null));
        }

        public void Dispose()
        {
            try { Directory.Delete(_dir, recursive: true); } catch (IOException) { } catch (UnauthorizedAccessException) { }
        }

        private string RealPath => Path.Combine(_dir, "L_Struct.znasset");

        private HeadlessEntityAssetEditHost Host() => new(_mount, _serializer, _factory);

        private LevelAsset ReadBack()
        {
            var level = (LevelAsset)_serializer.Read(RealPath)!;
            EntityAssetPersistence.Hydrate(level, _factory);
            return level;
        }

        private static IEnumerable<Entity> All(IEnumerable<Entity> roots) =>
            roots.SelectMany(e => new[] { e }.Concat(All(e.Children)));

        // ===== zen.exe(ファイル)=====

        [Fact]
        public async Task CreateAddRemoveReparentDelete_RoundTripThroughTheFile()
        {
            LevelStructureResponse created = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
            {
                Level = LevelPath, Name = "Probe", Parent = 1, Components = ["ReflectionProbeComponent"],
            }, _context);

            Assert.True(created.Applied && created.Saved);
            Assert.Equal(1, created.Parent);
            // requires(Transform)が先に解決される = GUI の Create Entity と同じ組み立て。
            Assert.Equal(new[] { "TransformComponent", "ReflectionProbeComponent" }, created.Components.Select(c => c.Split('#')[0]));
            Entity probe = All(ReadBack().Entities).Single(e => e.Name == "Probe");
            Assert.Equal(new[] { "TransformComponent", "ReflectionProbeComponent" }, probe.Components.Select(c => c.Type.Name));

            LevelStructureResponse added = await new LevelComponentAddHandler(Host(), _factory).HandleAsync(new LevelComponentAddRequest
                { Level = LevelPath, Entity = created.Entity, Type = "TagComponent" }, _context);
            Assert.Single(added.Components);
            await new LevelComponentRemoveHandler(Host()).HandleAsync(new LevelComponentRemoveRequest
                { Level = LevelPath, Entity = created.Entity, Component = "ReflectionProbeComponent" }, _context);
            probe = All(ReadBack().Entities).Single(e => e.Name == "Probe");
            Assert.Equal(new[] { "TransformComponent", "TagComponent" }, probe.Components.Select(c => c.Type.Name));

            await new LevelEntityReparentHandler(Host()).HandleAsync(new LevelEntityReparentRequest
                { Level = LevelPath, Entity = created.Entity }, _context); // --parent なし = ルート
            LevelAsset level = ReadBack();
            Assert.Contains(level.Entities, e => e.Name == "Probe");
            Assert.Empty(level.Entities.Single(e => e.Name == "Root").Children);

            LevelStructureResponse deleted = await new LevelEntityDeleteHandler(Host()).HandleAsync(new LevelEntityDeleteRequest
                { Level = LevelPath, Entity = created.Entity }, _context);
            Assert.Equal(new[] { created.Entity }, deleted.Entities);
            Assert.DoesNotContain(All(ReadBack().Entities), e => e.Name == "Probe");
        }

        [Fact]
        public async Task CreatedIdsDoNotCollideWithExistingOnes()
        {
            // ファイルから組んだ文書の採番は既存の最大 id の続きから(保存し直しても既存と衝突しない)。
            LevelStructureResponse a = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "A" }, _context);
            LevelStructureResponse b = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "B" }, _context);

            Assert.NotEqual(1, a.Entity);
            Assert.NotEqual(a.Entity, b.Entity);
            List<Entity> all = All(ReadBack().Entities).ToList();
            Assert.Equal(all.Count, all.Select(e => e.Id).Distinct().Count());
            List<ComponentId> components = all.SelectMany(e => e.Components).Select(c => c.Id).ToList();
            Assert.Equal(components.Count, components.Distinct().Count());
        }

        [Fact]
        public async Task DryRun_ReportsTheChange_WithoutWriting()
        {
            byte[] before = File.ReadAllBytes(RealPath);

            LevelStructureResponse response = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "X", DryRun = true }, _context);

            Assert.False(response.Applied);
            Assert.True(response.Change.WouldChange);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        }

        [Fact]
        public async Task InvalidRequests_AreArgumentErrors_AndChangeNothing()
        {
            byte[] before = File.ReadAllBytes(RealPath);

            OperationException unknownType = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelComponentAddHandler(Host(), _factory).HandleAsync(new LevelComponentAddRequest
                    { Level = LevelPath, Entity = 1, Type = "NoSuch" }, _context));
            OperationException secondTransform = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelComponentAddHandler(Host(), _factory).HandleAsync(new LevelComponentAddRequest
                    { Level = LevelPath, Entity = 1, Type = "TransformComponent" }, _context));
            OperationException intoItself = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityReparentHandler(Host()).HandleAsync(new LevelEntityReparentRequest
                    { Level = LevelPath, Entity = 1, Parent = 1 }, _context));
            OperationException missing = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityDeleteHandler(Host()).HandleAsync(new LevelEntityDeleteRequest { Level = LevelPath, Entity = 99 }, _context));

            Assert.All(new[] { unknownType, secondTransform, intoItself, missing },
                e => Assert.Equal(OperationExitCode.InvalidArguments, e.ExitCode));
            Assert.Contains("unknown component type", unknownType.Message);
            Assert.Contains("DisallowMultiple", secondTransform.Message);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        }

        [Fact]
        public async Task Reparent_InPlaceIsNoChange_AndOutOfRangeIndexIsAnArgumentError()
        {
            await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest { Level = LevelPath, Name = "A" }, _context);
            byte[] before = File.ReadAllBytes(RealPath);

            // Root はルートの 0 番目 = そこへの付け替えは変更なし(書かない・Undo を積まない)。
            LevelStructureResponse stay = await new LevelEntityReparentHandler(Host()).HandleAsync(new LevelEntityReparentRequest
                { Level = LevelPath, Entity = 1, Index = 0 }, _context);
            OperationException outOfRange = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityReparentHandler(Host()).HandleAsync(new LevelEntityReparentRequest
                    { Level = LevelPath, Entity = 1, Index = 5 }, _context));
            OperationException createOutOfRange = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                    { Level = LevelPath, Name = "B", Index = 9 }, _context));

            Assert.False(stay.Applied);
            Assert.False(stay.Change.WouldChange);
            Assert.Empty(stay.Change.Affected);
            Assert.Equal(OperationExitCode.InvalidArguments, outOfRange.ExitCode);
            Assert.Equal(OperationExitCode.InvalidArguments, createOutOfRange.ExitCode);
            Assert.Contains("out of range", outOfRange.Message);
            Assert.Equal(before, File.ReadAllBytes(RealPath));
        }

        [Fact]
        public async Task WithExtensionData_TreeAndOrderEditsAreRefused_ButAppendingAndComponentsAreAllowed()
        {
            // 拡張(Prefab の配置など)の個体はファイルから組んだ文書に載らないが、配置の記録は「全兄弟の中の位置」で残る。
            // 消す・付け替える・位置を指定して作ると、開いたときに並びがずれる / 配置が残って復活する。
            await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest { Level = LevelPath, Name = "A" }, _context);
            var serialized = (LevelAsset)_serializer.Read(RealPath)!;
            serialized.Extensions.Add(new DocumentExtensionRecord { Kind = "prefab", Data = new byte[] { 1 } });
            File.WriteAllBytes(RealPath, _serializer.Write(serialized, AssetId.New(), editorMetadata: null));
            byte[] before = File.ReadAllBytes(RealPath);

            OperationException delete = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityDeleteHandler(Host()).HandleAsync(new LevelEntityDeleteRequest { Level = LevelPath, Entity = 1 }, _context));
            OperationException reparent = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityReparentHandler(Host()).HandleAsync(new LevelEntityReparentRequest { Level = LevelPath, Entity = 1 }, _context));
            OperationException insert = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest { Level = LevelPath, Name = "X", Index = 0 }, _context));

            Assert.All(new[] { delete, reparent, insert }, e =>
            {
                Assert.Equal(OperationExitCode.InvalidArguments, e.ExitCode);
                Assert.Contains("editor", e.Hint);
            });
            Assert.Equal(before, File.ReadAllBytes(RealPath));

            // 末尾への作成は記録の位置を動かさない・コンポーネントはファイルの個体だけに当たる = 許す。
            LevelStructureResponse appended = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "Y" }, _context);
            await new LevelComponentAddHandler(Host(), _factory).HandleAsync(new LevelComponentAddRequest
                { Level = LevelPath, Entity = appended.Entity, Type = "TagComponent" }, _context);
            LevelAsset level = ReadBack();
            Assert.Equal("Y", level.Entities[^1].Name);
            Assert.Single(level.Extensions); // 拡張のブロブは触らずに書き戻す
        }

        [Fact]
        public async Task WithoutTheSchema_CreatingComponentsFailsLoudly()
        {
            OperationException error = await Assert.ThrowsAsync<OperationException>(() =>
                new LevelEntityCreateHandler(Host(), factory: null).HandleAsync(new LevelEntityCreateRequest { Level = LevelPath }, _context));

            Assert.Contains("schema", error.Message);
        }

        // ===== 一覧(level.entity.list)=====

        [Fact]
        public async Task List_ReturnsIdsParentsPathsAndComponents_AndWritesNothing()
        {
            LevelStructureResponse probe = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "Probe", Parent = 1, Components = ["ReflectionProbeComponent"] }, _context);
            LevelStructureResponse leaf = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "Leaf", Parent = probe.Entity, Components = ["TagComponent"] }, _context);
            byte[] before = File.ReadAllBytes(RealPath);

            LevelEntityListResponse all = await new LevelEntityListHandler(Host(), _factory).HandleAsync(new LevelEntityListRequest { Level = LevelPath }, _context);

            Assert.Equal(before, File.ReadAllBytes(RealPath)); // 読むだけ
            Assert.Equal(3, all.EntityCount);
            Assert.False(all.OpenInEditor || all.Filtered || all.Truncated || all.PrefabInstancesHidden);
            Assert.Equal(new[] { "Root", "Probe", "Leaf" }, all.Entities.Select(e => e.Name));
            LevelEntityEntry p = all.Entities[1];
            Assert.Equal((probe.Entity, 1L, 1, "Root/Probe"), (p.Id, p.Parent, p.Depth, p.Path));
            Assert.Equal(new[] { "TransformComponent", "ReflectionProbeComponent" }, p.Components.Select(c => c.Type));
            Assert.All(p.Components, c => Assert.Null(c.Values)); // 値は --components のときだけ
            // 一覧の id はそのまま他の op に渡せる(id を探す総当たりが要らない)。
            await new LevelComponentRemoveHandler(Host()).HandleAsync(new LevelComponentRemoveRequest
                { Level = LevelPath, Entity = leaf.Entity, Component = all.Entities[2].Components.Single(c => c.Type == "TagComponent").Id.ToString() }, _context);

            LevelEntityListResponse shallow = await new LevelEntityListHandler(Host(), _factory).HandleAsync(new LevelEntityListRequest
                { Level = LevelPath, Depth = 1 }, _context);
            Assert.Equal(new[] { "Root", "Probe" }, shallow.Entities.Select(e => e.Name));
        }

        [Fact]
        public async Task List_FiltersByTypeIncludingDerived_NameAndSubtree()
        {
            LevelStructureResponse probe = await new LevelEntityCreateHandler(Host(), _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "Probe", Parent = 1, Components = ["ReflectionProbeComponent"] }, _context);
            var handler = new LevelEntityListHandler(Host(), _factory);

            LevelEntityListResponse byType = await handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath, Type = "ReflectionProbeComponent" }, _context);
            LevelEntityListResponse byBase = await handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath, Type = "EntityComponent" }, _context);
            LevelEntityListResponse byName = await handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath, Name = "pro" }, _context);
            LevelEntityListResponse subtree = await handler.HandleAsync(new LevelEntityListRequest
                { Level = LevelPath, Entity = probe.Entity, Components = true }, _context);

            Assert.Equal(new[] { probe.Entity }, byType.Entities.Select(e => e.Id));
            Assert.True(byType.Filtered);
            Assert.Equal(2, byBase.Entities.Count); // 基底型の指定は派生型(Transform・ReflectionProbe)を拾う
            Assert.Equal(new[] { probe.Entity }, byName.Entities.Select(e => e.Id)); // 大文字小文字を区別しない
            LevelEntityEntry only = Assert.Single(subtree.Entities);
            Assert.Equal("Root/Probe", only.Path);
            Assert.NotNull(only.Components.Single(c => c.Type == "ReflectionProbeComponent").Values?["_radius"]);
        }

        [Fact]
        public async Task List_UnknownTypeOrEntity_IsAnArgumentError_AndFileExtensionsAreReported()
        {
            var handler = new LevelEntityListHandler(Host(), _factory);
            OperationException type = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath, Type = "NoSuch" }, _context));
            OperationException entity = await Assert.ThrowsAsync<OperationException>(() =>
                handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath, Entity = 99 }, _context));
            Assert.Equal(OperationExitCode.InvalidArguments, type.ExitCode);
            Assert.Equal(OperationExitCode.InvalidArguments, entity.ExitCode);

            // ファイルから読むと Prefab の配置の派生個体は載らない = そのことを応答で伝える(黙って欠けた一覧を返さない)。
            var serialized = (LevelAsset)_serializer.Read(RealPath)!;
            serialized.Extensions.Add(new DocumentExtensionRecord { Kind = "prefab", Data = new byte[] { 1 } });
            File.WriteAllBytes(RealPath, _serializer.Write(serialized, AssetId.New(), editorMetadata: null));
            LevelEntityListResponse listed = await handler.HandleAsync(new LevelEntityListRequest { Level = LevelPath }, _context);
            Assert.True(listed.PrefabInstancesHidden);
            Assert.Contains("prefab placements", listed.Summary);
        }

        // ===== エディタで開いている文書(同じハンドラ・窓口だけ違う)=====

        private sealed class OpenDocumentHost(EntityDocument document) : IEntityAssetEditHost
        {
            public string Name => OperationHosts.Editor;

            public Task<EntityAssetEdit> OpenAsync(string levelPath, CancellationToken cancellation = default) =>
                Task.FromResult<EntityAssetEdit>(new Edit(document, levelPath));

            public Task<EntityAssetView> ReadAsync(string levelPath, CancellationToken cancellation = default) =>
                Task.FromResult(new EntityAssetView(document, levelPath, IsOpenInEditor: true, HasUnloadedExtensions: false));

            private sealed class Edit(EntityDocument document, string path) : EntityAssetEdit(document, path)
            {
                public override bool IsOpenInEditor => true;

                public override Task<bool> CommitAsync(bool save, CancellationToken cancellation = default) => Task.FromResult(false);
            }
        }

        [Fact]
        public async Task OpenDocument_EachOperationIsOneUndoStep_ThroughChanged()
        {
            LevelAsset level = ReadBack();
            var history = new UndoRedoHistory();
            var document = new EntityDocument(level, history);
            var batches = new List<SceneChangeBatch>();
            document.Changed += batches.Add;
            var host = new OpenDocumentHost(document);

            LevelStructureResponse created = await new LevelEntityCreateHandler(host, _factory).HandleAsync(new LevelEntityCreateRequest
                { Level = LevelPath, Name = "Probe", Components = ["ReflectionProbeComponent"], NoSave = true }, _context);
            Assert.True(created.OpenInEditor);
            Assert.Equal(1, history.AppliedCount);
            Assert.Single(batches);
            Assert.True(document.IsDirty);

            await new LevelComponentAddHandler(host, _factory).HandleAsync(new LevelComponentAddRequest
                { Level = LevelPath, Entity = created.Entity, Type = "TagComponent", NoSave = true }, _context);
            Assert.Equal(2, history.AppliedCount);

            // 一覧は開いている文書(保存していない編集も)を読む。
            LevelEntityListResponse listed = await new LevelEntityListHandler(host, _factory).HandleAsync(new LevelEntityListRequest { Level = LevelPath }, _context);
            Assert.True(listed.OpenInEditor);
            Assert.Contains(listed.Entities, e => e.Id == created.Entity && e.Components.Any(c => c.Type == "TagComponent"));

            history.Undo();
            history.Undo();
            Assert.DoesNotContain(All(level.Entities), e => e.Name == "Probe");
        }
    }
}
