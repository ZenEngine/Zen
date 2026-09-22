using System;
using System.Collections.Generic;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Sync;

namespace ZenEditor.Tests
{
    public class SceneServiceTests
    {
        private sealed class RecordingSceneSyncBridge : ISceneSyncBridge
        {
            public List<SceneSyncMessage> Sent { get; } = new();

            public event Action<SceneSyncMessage>? Received
            {
                add { }
                remove { }
            }

            public void Send(SceneSyncMessage message) => Sent.Add(message);
        }

        // 空のレジストリ(走査なし)= どの id も解決できない → LoadAssetAsync は無効ハンドルを返す。
        private static SceneService Make()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
            return new(assets, new UndoRedoHistory(), sessions);
        }

        [Fact]
        public void NoActiveScene_Initially()
        {
            SceneService svc = Make();
            Assert.Null(svc.ActiveScene);
            Assert.False(svc.ActiveSceneId.IsValid);
        }

        [Fact]
        public void NewEmptyScene_CreatesDocument_AndEditsRaiseContentChanged()
        {
            SceneService svc = Make();
            svc.NewEmptyScene("L");

            Assert.NotNull(svc.ActiveDocument);
            Assert.Same(svc.ActiveScene, svc.ActiveDocument!.Asset);

            bool content = false;
            svc.SceneContentChanged += () => content = true;

            EntityId id = svc.ActiveDocument.AllocateEntityId();
            svc.ActiveDocument.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));

            Assert.True(content); // document.Changed → SceneContentChanged の橋渡し
            Assert.True(svc.ActiveDocument.Index.TryGetEntity(id, out _));
        }

        [Fact]
        public void Edited_CarriesKindAndEntity()
        {
            SceneService svc = Make();
            svc.NewEmptyScene("L");
            EntityDocument doc = svc.ActiveDocument!;
            SceneChangeBatch? last = null;
            svc.Edited += b => last = b;

            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));
            Assert.Equal(SceneChangeKind.Created, last!.Changes[0].Kind);
            Assert.Equal(id, last.Changes[0].Entity);

            doc.ApplyLocalChange(new RenameEntity(id, "B"));
            Assert.Equal(SceneChangeKind.Renamed, last!.Changes[0].Kind);
            Assert.Equal(id, last.Changes[0].Entity);
        }

        /// <summary>
        /// Delete は選択の解除まで含めて **1 Undo エントリ**。選択は履歴に積まれるので、別エントリになると
        /// Ctrl+Z 1 回で選択だけが戻り、個体が戻らない(= 削除が取り消せないように見える)。
        /// </summary>
        [Fact]
        public void OutlinerDataSource_Delete_IsOneUndoEntry_WithDeselection()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
            var history = new UndoRedoHistory();
            var svc = new SceneService(assets, history, sessions);
            var selection = new SelectionService(history);
            var ds = new SceneOutlinerDataSource(svc, selection);
            svc.NewEmptyScene("L");

            EntityDocument doc = svc.ActiveDocument!;
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));
            Assert.True(doc.Index.TryGetEntity(id, out Entity entity));
            selection.SetSelection(new object[] { entity });
            int before = history.AppliedCount;

            ds.DeleteEntities(new[] { entity });
            // アウトライナーは行が消えた後に「選択なし」を publish する。先に外してあるので記録されない。
            selection.SetSelection(Array.Empty<object>());

            Assert.False(doc.Index.TryGetEntity(id, out _));
            Assert.Empty(selection.Selection);
            Assert.Equal(before + 1, history.AppliedCount);
            Assert.Equal("Delete Entity", history.History[^1].Label);

            history.Undo(); // 1 回で 個体 + 選択 が戻る
            Assert.True(doc.Index.TryGetEntity(id, out Entity restored));
            Assert.Same(entity, restored);
            Assert.Same(entity, Assert.Single(selection.Selection));
        }

        /// <summary>
        /// 親と子を両方選んで Delete しても壊れない。親の Unlink で子は索引から消えるので、子の DeleteEntity を
        /// そのまま積むと GetEntity が投げる(選択順が親→子のとき)。最上位だけ削除し、Undo で子ごと戻る。
        /// </summary>
        [Fact]
        public void OutlinerDataSource_Delete_ParentAndChildSelected_DeletesOnceAndUndoRestoresBoth()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
            var history = new UndoRedoHistory();
            var svc = new SceneService(assets, history, sessions);
            var selection = new SelectionService(history);
            var ds = new SceneOutlinerDataSource(svc, selection);
            svc.NewEmptyScene("L");

            EntityDocument doc = svc.ActiveDocument!;
            EntityId parentId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(parentId, EntityId.None, 0, "P"));
            EntityId childId = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(childId, parentId, 0, "C"));
            Assert.True(doc.Index.TryGetEntity(parentId, out Entity parent));
            Assert.True(doc.Index.TryGetEntity(childId, out Entity child));
            selection.SetSelection(new object[] { parent, child });
            int before = history.AppliedCount;

            ds.DeleteEntities(new[] { parent, child }); // 親→子の順(子→親でも同じ結果)

            Assert.False(doc.Index.TryGetEntity(parentId, out _));
            Assert.False(doc.Index.TryGetEntity(childId, out _));
            Assert.Empty(selection.Selection);
            Assert.Equal(before + 1, history.AppliedCount);
            Assert.Equal("Delete Entity", history.History[^1].Label); // 実際に消した個体は 1 つ

            history.Undo();
            Assert.True(doc.Index.TryGetEntity(parentId, out _));
            Assert.True(doc.Index.TryGetEntity(childId, out _));
            Assert.Equal(parentId, doc.Index.ParentOf(childId));
            Assert.Equal(2, selection.Selection.Count);

            history.Redo();
            Assert.False(doc.Index.TryGetEntity(parentId, out _));
            Assert.False(doc.Index.TryGetEntity(childId, out _));
        }

        [Fact]
        public void OutlinerDataSource_ForwardsEdited()
        {
            SceneService svc = Make();
            var ds = new SceneOutlinerDataSource(svc);
            svc.NewEmptyScene("L");

            SceneChangeBatch? forwarded = null;
            ds.Edited += b => forwarded = b;

            EntityDocument doc = svc.ActiveDocument!;
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));

            Assert.Equal(id, forwarded!.Changes[0].Entity);
            Assert.Equal(SceneChangeKind.Created, forwarded.Changes[0].Kind);
        }

        [Fact]
        public async Task Edit_OnOpenedScene_MarksAssetManagerDirty()
        {
            var mount = new ContentMount(new List<PathPair>());
            var db = new ContentDatabase(mount, new ManagedDirectoryEnumerator(), sync: null);
            var sessions = new AssetSessionRegistry();
            var assets = new AssetManager(new AssetSerializer(new AssetTypeRegistry()), db, mount, db, sessions);
            var svc = new SceneService(assets, new UndoRedoHistory(), sessions);

            AssetId id = AssetId.New();
            assets.Register(id, new LevelAsset { Name = "L" }); // キャッシュ登録 → open はキャッシュヒット
            Assert.True(await svc.OpenSceneAsync(id));

            AssetDirtyChanged? evt = null;
            assets.DirtyChanged += e => evt = e;

            EntityDocument doc = svc.ActiveDocument!;
            doc.ApplyLocalChange(new CreateEntity(doc.AllocateEntityId(), EntityId.None, 0, "A"));

            Assert.True(assets.IsDirty(id));
            Assert.Equal(new AssetDirtyChanged(id, true), evt); // document.DirtyChanged → AssetManager へ橋渡し

            doc.ClearDirty();
            Assert.False(assets.IsDirty(id));
        }

        [Fact]
        public void OpenScene_To_Attach_Wiring_SendsSnapshotAndDiffs()
        {
            // SceneSyncContribution と同じ配線(ActiveSceneChanged → Attach)を手で組み、
            // シーンを開く→編集 が SceneSync bridge へ届くことを確認する。
            SceneService svc = Make();
            var bridge = new RecordingSceneSyncBridge();
            using var sync = new SceneSyncService(bridge);
            svc.ActiveSceneChanged += () => { if (svc.ActiveDocument is { } d) sync.Attach(d); };

            svc.NewEmptyScene("L"); // ActiveSceneChanged → Attach(初期スナップショット)
            Assert.IsType<BeginLoadLevel>(bridge.Sent[0]);
            Assert.IsType<EndLoadLevel>(bridge.Sent[^1]);

            EntityDocument doc = svc.ActiveDocument!;
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, EntityId.None, 0, "A"));

            // Spawn(+コンポーネント)の後に完成通知(EntityReady)が続く=ランタイムの結線点。
            var ready = Assert.IsType<EntityReadyMsg>(bridge.Sent[^1]);
            Assert.Equal(id, ready.Id);
            var spawn = Assert.IsType<SpawnEntity>(bridge.Sent[^2]);
            Assert.Equal(id, spawn.Id);
            Assert.Equal("A", spawn.Name);
        }

        [Fact]
        public async Task OpenScene_UnknownId_ReturnsFalse()
        {
            SceneService svc = Make();
            bool raised = false;
            svc.ActiveSceneChanged += () => raised = true;

            // 未知の id → registry が解決失敗 → 無効ハンドル → false。状態は変わらずイベントも出ない。
            bool ok = await svc.OpenSceneAsync(AssetId.New());

            Assert.False(ok);
            Assert.Null(svc.ActiveScene);
            Assert.False(raised);
        }
    }
}
