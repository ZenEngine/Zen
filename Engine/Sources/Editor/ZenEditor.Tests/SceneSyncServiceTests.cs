using System;
using System.Collections.Generic;
using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Core.Sync;
using Xunit;

namespace ZenEditor.Tests
{
    public class SceneSyncServiceTests
    {
        // テスト用のループバック bridge。送信を記録し、Runtime 発メッセージを注入できる。
        private sealed class FakeSceneSyncBridge : ISceneSyncBridge
        {
            public List<SceneSyncMessage> Sent { get; } = new();
            public event Action<SceneSyncMessage>? Received;
            public void Send(SceneSyncMessage message) => Sent.Add(message);
            public void InjectFromRuntime(SceneSyncMessage message) => Received?.Invoke(message);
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
        public void Attach_SendsChunkedSnapshot()
        {
            (EntityDocument doc, _) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            Create(doc, a, 0, "Child");

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge);
            bridge.Sent.Clear(); // 上の Create はまだ attach 前なので送られない

            sync.Attach(doc);

            Assert.IsType<BeginLoadLevel>(bridge.Sent.First());
            Assert.IsType<EndLoadLevel>(bridge.Sent.Last());
            Assert.Equal(2, bridge.Sent.OfType<SpawnEntity>().Count()); // A + Child
            // 親+index を持つ(attach 不要)。
            SpawnEntity child = bridge.Sent.OfType<SpawnEntity>().Single(s => s.Name == "Child");
            Assert.Equal(a, child.Parent);
        }

        [Fact]
        public void LocalEdit_SendsDiff_WithEditorOrigin()
        {
            (EntityDocument doc, _) = NewDoc();
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge);
            sync.Attach(doc);
            bridge.Sent.Clear();

            Create(doc, EntityId.None, 0, "New");

            // Spawn → (コンポーネント) → EntityReady(完成通知)。新規エンティティは必ず Ready で締める。
            Assert.Equal(2, bridge.Sent.Count);
            SpawnEntity spawn = Assert.IsType<SpawnEntity>(bridge.Sent[0]);
            Assert.Equal("New", spawn.Name);
            Assert.Equal(ChangeOrigin.Editor, spawn.Stamp.Origin);
            EntityReadyMsg ready = Assert.IsType<EntityReadyMsg>(bridge.Sent[1]);
            Assert.Equal(spawn.Id, ready.Id);
        }

        [Fact]
        public void OwnEcho_IsIgnored()
        {
            (EntityDocument doc, _) = NewDoc();
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge) { Mode = SceneSyncMode.Possess };
            sync.Attach(doc);

            // 自分の SessionId を持つ Runtime を装ったメッセージ(=エコー)は適用しない。
            var echo = new SpawnEntity(
                new ChangeStamp(sync.SessionId, 999, ChangeOrigin.Runtime),
                new EntityId(EntityId.RuntimeRangeStart | 1), EntityId.None, 0, "Echo");
            bridge.InjectFromRuntime(echo);

            Assert.Equal(0, doc.Index.EntityCount);
        }

        [Fact]
        public void Possess_AppliesRuntimeSpawn_AndDoesNotEchoBack()
        {
            (EntityDocument doc, _) = NewDoc();
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge) { Mode = SceneSyncMode.Possess };
            sync.Attach(doc);
            bridge.Sent.Clear();

            var rid = new EntityId(EntityId.RuntimeRangeStart | 7);
            bridge.InjectFromRuntime(new SpawnEntity(
                new ChangeStamp(Guid.NewGuid(), 1, ChangeOrigin.Runtime), rid, EntityId.None, 0, "FromRuntime"));

            Assert.True(doc.Index.TryGetEntity(rid, out Entity e));
            Assert.Equal("FromRuntime", e.Name);
            Assert.Empty(bridge.Sent); // 受信適用は送り返さない(echo 抑止)
        }

        [Fact]
        public void EditMode_IgnoresRuntimeChanges()
        {
            (EntityDocument doc, _) = NewDoc();
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge) { Mode = SceneSyncMode.Edit };
            sync.Attach(doc);

            bridge.InjectFromRuntime(new SpawnEntity(
                new ChangeStamp(Guid.NewGuid(), 1, ChangeOrigin.Runtime),
                new EntityId(EntityId.RuntimeRangeStart | 3), EntityId.None, 0, "X"));

            Assert.Equal(0, doc.Index.EntityCount); // Edit は Runtime 発を受けない
        }

        [Fact]
        public void UndoDelete_ReSpawnsEntity_NotDestroyAgain()
        {
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();
            EntityId a = Create(doc, EntityId.None, 0, "A");
            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge);
            sync.Attach(doc);
            bridge.Sent.Clear();

            doc.ApplyLocalChange(new DeleteEntity(a));
            Assert.IsType<DestroyEntity>(bridge.Sent.Single()); // 削除 → Destroy
            bridge.Sent.Clear();

            // Undo(復活): 型だけで方向を決めると Destroy を再送してしまう(=バグ)。方向反転で Spawn を送る。
            undo.Undo();
            Assert.Contains(bridge.Sent, m => m is SpawnEntity s && s.Name == "A");
            Assert.DoesNotContain(bridge.Sent, m => m is DestroyEntity);
        }
    }
}
