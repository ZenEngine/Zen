using System;
using System.Collections.Generic;
using System.IO;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Headless.Handlers;
using ZenEditor.Operations.Hosting;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <c>assets.set</c> の ScriptData 以外のアセット本体(Operations.md §6f 段 3 の本体の部分): [ZnProperty] の面へ JSON を当て、検証(範囲・知らない名前)→ 適用 → 保存。
    /// 例 = StaticMesh の <c>Lod0KeepRatio</c>(MeshletCookQuality.md §116.6)。編集の部品(Undo 履歴)は 1 本のスレッドに属するので、組み立てと op を同じスレッドで動かす。
    /// </summary>
    public sealed class AssetsSetReflectedTests : IDisposable
    {
        private readonly string _root = Path.Combine(Path.GetTempPath(), "ZenAssetsSetReflected_" + Guid.NewGuid().ToString("N"));
        private readonly ContentMount _mount;
        private readonly AssetSerializer _serializer;
        private readonly SingleThreadSynchronizationContext _ui = new("AssetsSetReflectedTestMain");
        private const string MeshPath = "/Game/SM_Proxy";

        public AssetsSetReflectedTests()
        {
            Directory.CreateDirectory(_root);
            _mount = new ContentMount(new List<PathPair> { new() { RootPath = "/Game", ContentPath = _root } });
            var types = new AssetTypeRegistry();
            types.RegisterType(new AssetTypeDescriptor { Type = typeof(StaticMeshAsset), DisplayName = "Static Mesh" });
            _serializer = new AssetSerializer(types);
            var mesh = new StaticMeshAsset { Name = "proxy", Geometry = new AssetBulkData(new byte[] { 0x5A, 0x4D, 0x47, 0x49, 1, 0, 1, 0 }) };
            File.WriteAllBytes(Path.Combine(_root, "SM_Proxy.znasset"), _serializer.Write(mesh, AssetId.New(), editorMetadata: null));
        }

        public void Dispose()
        {
            _ui.Dispose();
            try { Directory.Delete(_root, recursive: true); } catch { /* best effort */ }
        }

        private sealed class Stack : IDisposable
        {
            public ContentDatabase Content { get; }
            public AssetEditing Editing { get; }

            public Stack(ContentMount mount, AssetSerializer serializer)
            {
                Content = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
                Content.ScanAsync().GetAwaiter().GetResult();
                var sessions = new AssetSessionRegistry();
                var assets = new AssetManager(serializer, Content, mount, Content, sessions);
                Editing = new AssetEditing(mount, assets, new AssetEditGuard(assets, sessions, new AssetEditLocks()),
                    new AssetEditCommitter(assets, sessions, new UndoRedoHistory(), Array.Empty<IAssetEditObserver>()), new OperationHostName(OperationHosts.Headless));
            }

            public void Dispose() => Content.Dispose();
        }

        private Task OnUi(Func<Task> body) => _ui.Run(async () => { await body(); return true; });

        private static Task<AssetsSetResponse> SetAsync(Stack stack, string json, bool dryRun = false) =>
            new AssetsSetHandler(stack.Editing).HandleAsync(new AssetsSetRequest { Path = MeshPath, Values = json, DryRun = dryRun }, new OperationContext(CancellationToken.None));

        private StaticMeshAsset Reload() => Assert.IsType<StaticMeshAsset>(_serializer.Read(Path.Combine(_root, "SM_Proxy.znasset")));

        [Fact]
        public Task StaticMesh_Lod0KeepRatio_IsValidatedAppliedAndSaved() => OnUi(async () =>
        {
            using var stack = new Stack(_mount, _serializer);
            AssetsSetResponse dry = await SetAsync(stack, "{\"Lod0KeepRatio\": 0.5}", dryRun: true);
            Assert.True(dry.Stages.Validated);
            Assert.False(dry.Stages.Applied);
            Assert.True(dry.Change!.WouldChange);
            Assert.Equal(1.0f, Reload().Lod0KeepRatio); // dry-run は何も書かない

            AssetsSetResponse set = await SetAsync(stack, "{\"Lod0KeepRatio\": 0.5}");
            Assert.True(set.Stages.Applied);
            Assert.True(set.Stages.Saved);
            StaticMeshAsset reloaded = Reload();
            Assert.Equal(0.5f, reloaded.Lod0KeepRatio);
            Assert.Equal("proxy", reloaded.Name); // 書いていない項目はそのまま
        });

        [Fact]
        public Task StaticMesh_RejectsOutOfRangeAndUnknownField() => OnUi(async () =>
        {
            using var stack = new Stack(_mount, _serializer);
            OperationException tooBig = await Assert.ThrowsAsync<OperationException>(() => SetAsync(stack, "{\"Lod0KeepRatio\": 2}"));
            Assert.Equal(OperationExitCode.InvalidArguments, tooBig.ExitCode);
            OperationException unknown = await Assert.ThrowsAsync<OperationException>(() => SetAsync(stack, "{\"KeepRatio\": 0.5}"));
            Assert.Equal(OperationExitCode.InvalidArguments, unknown.ExitCode);
            Assert.Equal(1.0f, Reload().Lod0KeepRatio); // 失敗した書きは何も変えない
        });
    }
}
