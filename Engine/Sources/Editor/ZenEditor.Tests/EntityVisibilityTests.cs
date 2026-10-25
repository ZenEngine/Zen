using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Sync;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Mock;

namespace ZenEditor.Tests
{
    // Entity 可視性(Docs/Design/EntityVisibility.md §6 Editor テスト):
    //  - EntityRecord 往復(Visible=false が残る / 省略=true)
    //  - SetEntityVisible の Undo/Redo と Dirty
    //  - 目トグル(一時非表示)は document を Dirty にしない・Undo に積まない・ランタイムへは送る
    //  - 階層合成(自分/祖先の永続・一時フラグの AND)
    //  - SceneSync: Spawn に Visible が乗り、VisibilityChanged が SetEntityVisibilityMsg になる
    [Collection("SerializationDiagnostics")]
    public sealed class EntityVisibilityTests
    {
        private sealed class FakeSceneSyncBridge : ISceneSyncBridge
        {
            public List<SceneSyncMessage> Sent { get; } = new();
#pragma warning disable CS0067
            public event Action<SceneSyncMessage>? Received;
#pragma warning restore CS0067
            public void Send(SceneSyncMessage message) => Sent.Add(message);
        }

        private static (EntityDocument doc, UndoRedoHistory undo) NewDoc()
        {
            var undo = new UndoRedoHistory();
            return (new EntityDocument(new LevelAsset { Name = "L" }, undo), undo);
        }

        private static EntityId Create(EntityDocument doc, EntityId parent, int index, string name)
        {
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, parent, index, name));
            return id;
        }

        [Fact]
        public void Record_RoundTripsVisibleAndDefaultsToTrue()
        {
            TypeRegistry schema = MockSchemaProvider.Build();
            var factory = new EntityFactory(schema);
            var asset = new LevelAsset { Name = "TestLevel" };
            asset.BindSchema(schema);
            var root = new Entity("Root") { Id = new EntityId(1), Visible = false };
            root.Children.Add(new Entity("Child") { Id = new EntityId(2) });
            asset.Entities.Add(root);

            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(asset);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));
            EntityAssetPersistence.Hydrate(loaded, factory);

            Entity restored = Assert.Single(loaded.Entities);
            Assert.False(restored.Visible);
            Assert.True(Assert.Single(restored.Children).Visible);

            // 旧ファイル相当: record に Visible が無い(既定値)→ true。
            Assert.True(new EntityRecord().Visible);
        }

        [Fact]
        public void SetEntityVisible_UndoRedo_AndDirty()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            doc.ClearDirty();

            doc.ApplyLocalChange(new SetEntityVisible(a, false));
            Assert.False(doc.GetEntity(a).Visible);
            Assert.True(doc.IsDirty);

            undo.Undo();
            Assert.True(doc.GetEntity(a).Visible);
            undo.Redo();
            Assert.False(doc.GetEntity(a).Visible);
        }

        [Fact]
        public void EditorHidden_DoesNotTouchDocument_ButSyncsToRuntime()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            doc.ClearDirty();

            var visibility = new EntityVisibilityService();
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, visibility: visibility);
            sync.Attach(doc);
            bridge.Sent.Clear();

            visibility.SetEditorHidden(a, true);

            Assert.False(doc.IsDirty);                 // 一時非表示は保存対象外
            Assert.True(doc.GetEntity(a).Visible);     // 永続フラグは不変
            SetEntityVisibilityMsg message = Assert.Single(bridge.Sent.OfType<SetEntityVisibilityMsg>());
            Assert.Equal(a, message.Id);
            Assert.True(message.Visible);
            Assert.True(message.EditorHidden);

            // 変化なしの再設定は通知しない。
            bridge.Sent.Clear();
            visibility.SetEditorHidden(a, true);
            Assert.Empty(bridge.Sent);

            // ShowAll で戻る。
            visibility.ShowAll();
            Assert.False(Assert.Single(bridge.Sent.OfType<SetEntityVisibilityMsg>()).EditorHidden);

            // Undo 履歴も汚していない: 次の Undo は(目トグルではなく)Create 自体を取り消す。
            undo.Undo();
            Assert.False(doc.Index.TryGetEntity(a, out _));
        }

        [Fact]
        public void HierarchyComposition_AndsAncestors()
        {
            (EntityDocument doc, _) = NewDoc();
            EntityId parent = Create(doc, EntityId.None, 0, "P");
            EntityId child = Create(doc, parent, 0, "C");
            EntityId grandchild = Create(doc, child, 0, "G");
            var visibility = new EntityVisibilityService();

            Assert.True(visibility.IsVisibleInHierarchy(doc.GetEntity(grandchild), doc));

            visibility.SetEditorHidden(parent, true);
            Assert.False(visibility.IsVisibleInHierarchy(doc.GetEntity(parent), doc));
            Assert.False(visibility.IsVisibleInHierarchy(doc.GetEntity(child), doc));
            Assert.False(visibility.IsVisibleInHierarchy(doc.GetEntity(grandchild), doc));
            Assert.False(visibility.IsEditorHidden(child)); // 子の入力ビットは触らない

            visibility.SetEditorHidden(parent, false);
            doc.ApplyLocalChange(new SetEntityVisible(child, false)); // 永続フラグも同じ式
            Assert.True(visibility.IsVisibleInHierarchy(doc.GetEntity(parent), doc));
            Assert.False(visibility.IsVisibleInHierarchy(doc.GetEntity(child), doc));
            Assert.False(visibility.IsVisibleInHierarchy(doc.GetEntity(grandchild), doc));
        }

        [Fact]
        public void Sync_SpawnCarriesVisible_AndVisibilityChangeTranslates()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            doc.ApplyLocalChange(new SetEntityVisible(a, false));
            var visibility = new EntityVisibilityService();
            visibility.SetEditorHidden(a, true);

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, visibility: visibility);
            sync.Attach(doc);

            // スナップショット: Spawn に永続フラグ、別途 一時非表示が乗る。
            SpawnEntity spawn = Assert.Single(bridge.Sent.OfType<SpawnEntity>());
            Assert.False(spawn.Visible);
            SetEntityVisibilityMsg snapshotHidden = Assert.Single(bridge.Sent.OfType<SetEntityVisibilityMsg>());
            Assert.False(snapshotHidden.Visible);
            Assert.True(snapshotHidden.EditorHidden);

            // 永続フラグの変更 → 状態ベースで 2 ビットを送る。Undo も同じメッセージで戻る。
            bridge.Sent.Clear();
            doc.ApplyLocalChange(new SetEntityVisible(a, true));
            SetEntityVisibilityMsg changed = Assert.Single(bridge.Sent.OfType<SetEntityVisibilityMsg>());
            Assert.True(changed.Visible);
            Assert.True(changed.EditorHidden);

            bridge.Sent.Clear();
            undo.Undo();
            Assert.False(Assert.Single(bridge.Sent.OfType<SetEntityVisibilityMsg>()).Visible);
        }
    }
}
