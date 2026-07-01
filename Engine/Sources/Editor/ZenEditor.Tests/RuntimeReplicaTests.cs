using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using Xunit;

namespace ZenEditor.Tests
{
    // Editor(SceneSyncService) ⇔ Runtime(RuntimeSceneReplica) を in-process チャネルで実接続した往復検証。
    public class RuntimeReplicaTests
    {
        private static (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) Connect(SceneSyncMode mode)
        {
            var channel = new InProcessSceneSyncChannel();
            var doc = new WorldDocument(new WorldAsset { Name = "L" }, new UndoService());
            var sync = new SceneSyncService(channel.EditorEndpoint) { Mode = mode };
            var replica = new RuntimeSceneReplica(channel.RuntimeEndpoint);
            return (doc, sync, replica);
        }

        private static EntityId Create(WorldDocument doc, EntityId parent, int index, string name)
        {
            EntityId id = doc.AllocateEntityId();
            doc.ApplyLocalChange(new CreateEntity(id, parent, index, name));
            return id;
        }

        [Fact]
        public void Snapshot_BuildsRuntimeReplica()
        {
            (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) = Connect(SceneSyncMode.Edit);
            EntityId a = Create(doc, EntityId.None, 0, "A");
            EntityId child = Create(doc, a, 0, "Child");

            sync.Attach(doc);

            Assert.False(replica.IsLoading); // EndLoadLevel で確定
            Assert.Equal(2, replica.Count);
            Assert.True(replica.TryGet(a, out ReplicaEntity ra));
            Assert.Equal("A", ra.Name);
            Assert.True(replica.TryGet(child, out ReplicaEntity rc));
            Assert.Equal(a, rc.Parent); // 親+index で階層が再現される
        }

        [Fact]
        public void EditorEdits_ReplicateToRuntime()
        {
            (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) = Connect(SceneSyncMode.Edit);
            sync.Attach(doc);

            EntityId a = Create(doc, EntityId.None, 0, "A");
            Assert.True(replica.TryGet(a, out ReplicaEntity ra) && ra.Name == "A");

            doc.ApplyLocalChange(new RenameEntity(a, "Renamed"));
            Assert.True(replica.TryGet(a, out ra) && ra.Name == "Renamed");

            doc.ApplyLocalChange(new DeleteEntity(a));
            Assert.False(replica.TryGet(a, out _));
            Assert.Equal(0, replica.Count);
        }

        [Fact]
        public void RuntimeSpawn_InPossess_ReachesEditorDocument_NoEchoLoop()
        {
            (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) = Connect(SceneSyncMode.Possess);
            sync.Attach(doc);

            EntityId rid = replica.RuntimeSpawn(EntityId.None, 0, "FromRuntime");

            Assert.True(doc.Index.TryGetEntity(rid, out Entity e)); // Editor モデルへ反映
            Assert.Equal("FromRuntime", e.Name);
            Assert.True(rid.IsRuntimeSpawned);
            Assert.Equal(1, replica.Count); // エコーで二重生成されない
        }

        [Fact]
        public void RuntimeRename_InPossess_UpdatesEditorEntity()
        {
            (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) = Connect(SceneSyncMode.Possess);
            EntityId a = Create(doc, EntityId.None, 0, "A");
            sync.Attach(doc); // replica に A が乗る

            replica.RuntimeRename(a, "ByRuntime");

            Assert.Equal("ByRuntime", doc.GetEntity(a).Name);
        }

        [Fact]
        public void RuntimeChange_InEditMode_DoesNotTouchEditor()
        {
            (WorldDocument doc, SceneSyncService sync, RuntimeSceneReplica replica) = Connect(SceneSyncMode.Edit);
            EntityId a = Create(doc, EntityId.None, 0, "A");
            sync.Attach(doc);

            replica.RuntimeRename(a, "ShouldBeIgnored");

            Assert.Equal("A", doc.GetEntity(a).Name); // Edit は Runtime 発を受けない
        }
    }
}
