using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Operations;
using ZenEditor.Operations.Headless;

namespace ZenEditor.Tests
{
    /// <summary>
    /// アセットを書く op の保護(<see cref="AssetEditGuard"/>。Operations.md §6f.3)。条件は「操作の途中」と「置き換えで捨てる未保存の変更」だけで、
    /// 編集タブが開いているだけでは普通の書き込みを拒否しない(op はエディタと同じ共有実体を書く)。
    /// </summary>
    public sealed class AssetEditGuardTests
    {
        private sealed class DirtyOnlyAssets(bool dirty) : IAssetManager
        {
            public bool IsDirty(AssetId id) => dirty;
            public IReadOnlyCollection<AssetId> DirtyAssets => Array.Empty<AssetId>();
            public void MarkDirty(AssetId id) { }
            public void ClearDirty(AssetId id) { }
            public event Action<AssetDirtyChanged>? DirtyChanged { add { } remove { } }
            public Task<AssetHandle<T>> LoadAssetAsync<T>(AssetId id, CancellationToken cancellationToken = default) where T : Asset => throw new NotSupportedException();
            public Task SaveAsync(Asset assetToSave) => throw new NotSupportedException();
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) => throw new NotSupportedException();
            public Task ReplaceAsync(AssetId id, Asset asset, string? editorMetadata) => throw new NotSupportedException();
            public event Action<AssetId>? Saved { add { } remove { } }
            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset => throw new NotSupportedException();
            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset => throw new NotSupportedException();
            public T Get<T>(AssetHandle<T> handle) where T : Asset => throw new NotSupportedException();
            public bool TryGetUntyped(AssetHandle handle, out Asset asset) => throw new NotSupportedException();
        }

        private sealed class StubSession(Asset asset) : IAssetSession
        {
            public AssetId AssetId => asset.AssetId;
            public Asset Asset => asset;
            public string? EditorMetadata => null;
            public bool IsDirty => false;
            public void MarkDirty() { }
            public void MarkSaved() { }
            public event Action<bool>? DirtyChanged { add { } remove { } }
        }

        private sealed class ProbeAsset : Asset;

        private static ProbeAsset Probe(AssetId id)
        {
            var asset = new ProbeAsset();
            asset.SetAssetId(id); // identity はロード / 登録時に Core が注入する(テストは直接)
            return asset;
        }

        private static (AssetEditGuard Guard, AssetEditLocks Locks, AssetSessionRegistry Sessions, AssetId Id) Build(bool dirty = false)
        {
            var locks = new AssetEditLocks();
            var sessions = new AssetSessionRegistry();
            return (new AssetEditGuard(new DirtyOnlyAssets(dirty), sessions, locks), locks, sessions, AssetId.New());
        }

        [Fact]
        public void Write_IsRefused_OnlyWhileAStrokeHoldsTheAsset()
        {
            (AssetEditGuard guard, AssetEditLocks locks, _, AssetId id) = Build();
            guard.ThrowIfBusy(id, "/Game/A"); // 占有なし = 通る
            using (locks.Acquire(id, "a terrain paint stroke is in progress"))
            {
                OperationException refused = Assert.Throws<OperationException>(() => guard.ThrowIfBusy(id, "/Game/A"));
                Assert.Contains("paint stroke", refused.Message);
                Assert.Contains("release the mouse button", refused.Hint);
            }
            guard.ThrowIfBusy(id, "/Game/A"); // 解放で通る
        }

        [Fact]
        public void Write_IsNotRefused_JustBecauseATabIsOpen()
        {
            (AssetEditGuard guard, _, AssetSessionRegistry sessions, AssetId id) = Build();
            sessions.Register(new StubSession(Probe(id)));
            guard.ThrowIfBusy(id, "/Game/A"); // タブは拒否の条件ではない(同じ共有実体を書き、タブはそれに追従する)
        }

        [Fact]
        public void Replace_IsRefused_WhileATabIsOpen_OrChangesAreUnsaved()
        {
            (AssetEditGuard guard, _, AssetSessionRegistry sessions, AssetId id) = Build();
            guard.ThrowIfReplaceBlocked(id, "/Game/A"); // 何も無ければ通る

            sessions.Register(new StubSession(Probe(id)));
            OperationException tab = Assert.Throws<OperationException>(() => guard.ThrowIfReplaceBlocked(id, "/Game/A"));
            Assert.Contains("open in an editor tab", tab.Message);
            sessions.Unregister(id);

            (AssetEditGuard dirtyGuard, _, _, AssetId dirtyId) = Build(dirty: true);
            OperationException dirty = Assert.Throws<OperationException>(() => dirtyGuard.ThrowIfReplaceBlocked(dirtyId, "/Game/B"));
            Assert.Contains("unsaved changes", dirty.Message);
        }

        [Fact]
        public void Replace_IsRefused_WhileAStrokeHoldsTheAsset()
        {
            (AssetEditGuard guard, AssetEditLocks locks, _, AssetId id) = Build();
            using IDisposable held = locks.Acquire(id, "a terrain paint stroke is in progress");
            Assert.Throws<OperationException>(() => guard.ThrowIfReplaceBlocked(id, "/Game/A"));
        }
    }
}
