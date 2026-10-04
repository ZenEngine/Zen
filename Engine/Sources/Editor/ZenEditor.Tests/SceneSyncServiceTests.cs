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

        // ===== オブジェクト参照(EntityReference.md)=====

        private static ZenEditor.Reflection.TypeRegistry BuildRefSchema()
        {
            var component = new ZenEditor.Reflection.ZnClass
            {
                Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<ZenEditor.Reflection.Property>(),
            };
            var door = new ZenEditor.Reflection.ZnClass
            {
                Id = "DoorComponent", Name = "DoorComponent", BaseId = "EntityComponent",
                Fields = Array.Empty<ZenEditor.Reflection.Property>(),
            };
            var lamp = new ZenEditor.Reflection.ZnClass
            {
                Id = "LampComponent", Name = "LampComponent", BaseId = "EntityComponent",
                Fields = new[]
                {
                    new ZenEditor.Reflection.Property { Name = "_door", Type = ZenEditor.Reflection.ZnTypeRef.ComponentRef("DoorComponent") },
                },
            };
            return new ZenEditor.Reflection.TypeRegistry("test", new ZenEditor.Reflection.ZnType[] { component, door, lamp });
        }

        /// <summary>fields(ZTFS v2)の中の "_door" の 16B を読む(low = entity, high = component)。</summary>
        private static (ulong Entity, ulong Component) ReadDoorRef(byte[] fields)
        {
            byte[] name = System.Text.Encoding.UTF8.GetBytes("_door");
            for (int i = 6; i + name.Length + 2 + 16 <= fields.Length; i++)
            {
                if (fields[i] == name.Length && fields.AsSpan(i + 1, name.Length).SequenceEqual(name)
                    && fields[i + 1 + name.Length] == 16 /* wire ObjectRef */)
                {
                    int at = i + 1 + name.Length + 2;
                    return (BitConverter.ToUInt64(fields, at), BitConverter.ToUInt64(fields, at + 8));
                }
            }
            throw new InvalidOperationException("_door が ObjectRef wire で見つかりません");
        }

        private static ZenEditor.Reflection.Entities.ComponentInstance AddComponent(
            EntityDocument doc, ZenEditor.Reflection.Entities.EntityFactory factory, EntityId owner, string typeName,
            string? doorRef = null)
        {
            ZenEditor.Reflection.Entities.ComponentInstance component = factory.CreateComponent(typeName)!;
            component.Id = doc.AllocateComponentId();
            if (doorRef != null)
            {
                component.Values.Fields["_door"] = new ZenEditor.Reflection.ScalarValue(doorRef);
            }
            doc.ApplyLocalChange(new AddComponentChange(owner, component));
            return component;
        }

        /// <summary>
        /// cook の入力として読んだ資産(例: マテリアルインスタンスの中間の親)を保存すると、それを読んで cook した**送信済み**の資産が
        /// 作り直されて送り直される(ランタイムの参照には現れない依存。Docs/Design/MaterialInstance.md §4)。未送信のものは送らない。
        /// </summary>
        [Fact]
        public void SavingACookInput_ResendsItsSentCookedDependents()
        {
            var bridge = new FakeSceneSyncBridge();
            AssetId leaf = new(1, 1), mid = new(2, 2), unrelated = new(3, 3), unsentDependent = new(4, 4);
            var resolver = new CookedDependentsAssetPaths(new Dictionary<AssetId, AssetId[]>
            {
                [mid] = new[] { leaf, unsentDependent },
            });
            using var sync = new SceneSyncService(bridge, schema: null, resolver);
            sync.EnsureAssetPathRegistered(leaf);
            sync.EnsureAssetPathRegistered(unrelated);
            bridge.Sent.Clear();

            sync.NotifyAssetSaved(mid); // mid 自体はランタイムに送っていない(Include のみ)

            Assert.Equal(new[] { leaf }, bridge.Sent.OfType<RegisterAssetPathMsg>().Select(m => m.Asset).ToArray());
        }

        private sealed class CookedDependentsAssetPaths(Dictionary<AssetId, AssetId[]> dependents) : ISyncAssetPathResolver
        {
            public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
            {
                absolutePath = $"C:/assets/{id}.znasset";
                dependencies = Array.Empty<AssetId>();
                return true;
            }

            public IReadOnlyList<AssetId> CookedDependentsOf(AssetId id) =>
                dependents.TryGetValue(id, out AssetId[]? found) ? found : Array.Empty<AssetId>();
        }

        private sealed class RecordingAssetPaths : ISyncAssetPathResolver
        {
            public bool TryResolve(AssetId id, out string absolutePath, out IReadOnlyList<AssetId> dependencies)
            {
                absolutePath = $"C:/assets/{id}.znasset";
                dependencies = Array.Empty<AssetId>();
                return true;
            }
        }

        [Fact]
        public void AssetRefsInsideNestedStructs_AreRegistered()
        {
            // 埋め込みカーブ(struct の中の資産参照)と、その配列。トップレベルの参照だけでなく struct の中も辿る。
            var curveStruct = new ZenEditor.Reflection.ZnStruct
            {
                Id = "RuntimeFloatCurve", Name = "RuntimeFloatCurve",
                Fields = new[] { new ZenEditor.Reflection.Property { Name = "asset", Type = ZenEditor.Reflection.ZnTypeRef.ResourceRef(AssetTypeId.Hash("Zen.CurveFloat")) } },
            };
            var baseClass = new ZenEditor.Reflection.ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<ZenEditor.Reflection.Property>() };
            var holder = new ZenEditor.Reflection.ZnClass
            {
                Id = "CurveHolderComponent", Name = "CurveHolderComponent", BaseId = "EntityComponent",
                Fields = new[]
                {
                    new ZenEditor.Reflection.Property { Name = "_falloff", Type = ZenEditor.Reflection.ZnTypeRef.Struct("RuntimeFloatCurve") },
                    new ZenEditor.Reflection.Property { Name = "_extra", Type = ZenEditor.Reflection.ZnTypeRef.Array(ZenEditor.Reflection.ZnTypeRef.Struct("RuntimeFloatCurve")) },
                },
            };
            var schema = new ZenEditor.Reflection.TypeRegistry("test", new ZenEditor.Reflection.ZnType[] { curveStruct, baseClass, holder });
            var factory = new ZenEditor.Reflection.Entities.EntityFactory(schema);
            (EntityDocument doc, _) = NewDoc();
            EntityId owner = Create(doc, EntityId.None, 0, "Holder");
            ZenEditor.Reflection.Entities.ComponentInstance component = factory.CreateComponent("CurveHolderComponent")!;
            component.Id = doc.AllocateComponentId();
            var first = new AssetId(11, 1);
            var second = new AssetId(22, 2);
            var falloff = new ZenEditor.Reflection.StructValue();
            falloff.Fields["asset"] = new ZenEditor.Reflection.ScalarValue(first.ToString());
            var element = new ZenEditor.Reflection.StructValue();
            element.Fields["asset"] = new ZenEditor.Reflection.ScalarValue(second.ToString());
            var extra = new ZenEditor.Reflection.ArrayValue();
            extra.Items.Add(element);
            component.Values.Fields["_falloff"] = falloff;
            component.Values.Fields["_extra"] = extra;
            doc.ApplyLocalChange(new AddComponentChange(owner, component));

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, schema, new RecordingAssetPaths());
            sync.Attach(doc);

            List<AssetId> registered = bridge.Sent.OfType<RegisterAssetPathMsg>().Select(m => m.Asset).ToList();
            Assert.Contains(first, registered);
            Assert.Contains(second, registered);
        }

        [Fact]
        public void ObjectRef_IsSentAsSessionIds_WithComponentId_AndResentAfterTargetArrives()
        {
            ZenEditor.Reflection.TypeRegistry schema = BuildRefSchema();
            var factory = new ZenEditor.Reflection.Entities.EntityFactory(schema);
            (EntityDocument doc, _) = NewDoc();

            // 参照元(Lamp)を先に、参照先(Door)を後に並べる = スナップショットの 1 パス目では相手が未着。
            EntityId lampId = Create(doc, EntityId.None, 0, "Lamp");
            EntityId doorId = Create(doc, EntityId.None, 1, "Door");
            ZenEditor.Reflection.Entities.ComponentInstance door = AddComponent(doc, factory, doorId, "DoorComponent");
            ZenEditor.Reflection.Entities.ComponentInstance lamp = AddComponent(
                doc, factory, lampId, "LampComponent", $"#{door.Id.Value}");

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, schema);
            sync.Attach(doc);

            List<AttachComponentMsg> lampAttaches = bridge.Sent.OfType<AttachComponentMsg>()
                .Where(m => m.ComponentTypeName == "LampComponent").ToList();
            Assert.Equal(2, lampAttaches.Count); // 1 パス目 + 全個体を送り終えた後の送り直し
            int lastSpawn = bridge.Sent.FindLastIndex(m => m is SpawnEntity);
            Assert.True(bridge.Sent.IndexOf(lampAttaches[1]) > lastSpawn); // 2 回目は相手(Door)の Spawn より後
            Assert.Equal(lamp.Id.Value, lampAttaches[1].ComponentId);      // 解決キー = セッションのコンポーネント id
            Assert.Equal((doorId.Value, door.Id.Value), ReadDoorRef(lampAttaches[1].Fields));

            // 参照を持たない型は送り直さない。
            Assert.Single(bridge.Sent.OfType<AttachComponentMsg>(), m => m.ComponentTypeName == "DoorComponent");
        }

        [Fact]
        public void UndoDelete_ResendsWholeSubtree_AndReferrersPointingIntoIt()
        {
            ZenEditor.Reflection.TypeRegistry schema = BuildRefSchema();
            var factory = new ZenEditor.Reflection.Entities.EntityFactory(schema);
            (EntityDocument doc, UndoRedoHistory undo) = NewDoc();

            EntityId lampId = Create(doc, EntityId.None, 0, "Lamp");
            EntityId houseId = Create(doc, EntityId.None, 1, "House");
            EntityId doorId = Create(doc, houseId, 0, "Door"); // 参照先は削除部分木の**子孫**
            ZenEditor.Reflection.Entities.ComponentInstance door = AddComponent(doc, factory, doorId, "DoorComponent");
            AddComponent(doc, factory, lampId, "LampComponent", $"#{door.Id.Value}");

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, schema);
            sync.Attach(doc);

            doc.ApplyLocalChange(new DeleteEntity(houseId));
            bridge.Sent.Clear();
            undo.Undo();

            // 部分木ごと戻る: ルートだけでなく子孫の Spawn / コンポーネント / Ready も送る(以前はルートだけだった)。
            Assert.Contains(bridge.Sent, m => m is SpawnEntity s && s.Name == "House");
            SpawnEntity doorSpawn = Assert.Single(bridge.Sent.OfType<SpawnEntity>(), s => s.Name == "Door");
            Assert.Equal(houseId, doorSpawn.Parent);
            Assert.Contains(bridge.Sent, m => m is AttachComponentMsg a && a.ComponentTypeName == "DoorComponent");
            Assert.Contains(bridge.Sent, m => m is EntityReadyMsg r && r.Id == doorId);

            // 戻ってきた個体を指していた参照元を送り直す(ランタイムはハンドルを引き直す)。Door の Spawn より後。
            AttachComponentMsg lampAttach = Assert.Single(bridge.Sent.OfType<AttachComponentMsg>(), m => m.ComponentTypeName == "LampComponent");
            Assert.True(bridge.Sent.IndexOf(lampAttach) > bridge.Sent.IndexOf(doorSpawn));
            Assert.Equal((doorId.Value, door.Id.Value), ReadDoorRef(lampAttach.Fields));
        }

        [Fact]
        public void MissingObjectRef_IsSentAsZero_NotOmitted()
        {
            ZenEditor.Reflection.TypeRegistry schema = BuildRefSchema();
            var factory = new ZenEditor.Reflection.Entities.EntityFactory(schema);
            (EntityDocument doc, _) = NewDoc();
            EntityId lampId = Create(doc, EntityId.None, 0, "Lamp");
            ZenEditor.Reflection.Entities.ComponentInstance lamp = AddComponent(doc, factory, lampId, "LampComponent", "99/#5");

            var bridge = new FakeSceneSyncBridge();
            using var sync = new SceneSyncService(bridge, schema);
            sync.Attach(doc);

            AttachComponentMsg attach = bridge.Sent.OfType<AttachComponentMsg>().Last();
            Assert.Equal((0UL, 0UL), ReadDoorRef(attach.Fields)); // 省略しない = ランタイム側の古い参照を確実に外す
            Assert.Equal("99/#5", ((ZenEditor.Reflection.ScalarValue)lamp.Values.Field("_door")!).AsString()); // エディタの値は消さない
        }
    }
}
