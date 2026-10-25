using System;
using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Prefab;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// テンプレート更新の伝播(P2)。**レベルを開き直さずに**配置済みインスタンスへ反映されること、
    /// そしてインスタンス側の上書きが生き残ることを確認する。
    /// </summary>
    public sealed class PrefabPropagationTests
    {
        private sealed class MutableSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _prefabs = new();

            public int LoadCount { get; private set; }

            public void Set(AssetId id, PrefabAsset prefab) => _prefabs[id] = prefab;

            public PrefabAsset? Load(AssetId id)
            {
                LoadCount++;
                return _prefabs.TryGetValue(id, out PrefabAsset? p) ? p : null;
            }

            public void Invalidate(AssetId id)
            {
            }
        }

        /// <summary>保存済み + 編集中(ライブ)の 2 層を持つソース(PrefabSource と同じ優先順位)。</summary>
        private sealed class LayeredSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _saved = new();
            private readonly Dictionary<AssetId, PrefabAsset> _live = new();

            public void Save(AssetId id, PrefabAsset prefab) => _saved[id] = prefab;

            public PrefabAsset? Load(AssetId id) =>
                _live.TryGetValue(id, out PrefabAsset? live) ? live : _saved.TryGetValue(id, out PrefabAsset? p) ? p : null;

            public void SetLive(AssetId id, PrefabAsset? prefab)
            {
                if (prefab == null)
                {
                    _live.Remove(id);
                }
                else
                {
                    _live[id] = prefab;
                }
            }
        }

        private sealed class FakeScene : ISceneService
        {
            public EntityDocument? Document { get; set; }

            public LevelAsset? ActiveScene => Document?.Asset as LevelAsset;
            public EntityDocument? ActiveDocument => Document;
            public AssetId ActiveSceneId => default;
            public System.Threading.Tasks.Task<bool> OpenSceneAsync(
                AssetId scene, System.Threading.CancellationToken cancellationToken = default)
                => System.Threading.Tasks.Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public System.Threading.Tasks.Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName)
                => System.Threading.Tasks.Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }

        private sealed class FakeAssetManager : IAssetManager
        {
            public bool IsDirty(AssetId id) => false;
            public IReadOnlyCollection<AssetId> DirtyAssets => Array.Empty<AssetId>();
            public void MarkDirty(AssetId id) { }
            public void ClearDirty(AssetId id) { }
            public event Action<AssetDirtyChanged>? DirtyChanged { add { } remove { } }
            public event Action<AssetId>? Saved;
            public void RaiseSaved(AssetId id) => Saved?.Invoke(id);
            public System.Threading.Tasks.Task<AssetHandle<T>> LoadAssetAsync<T>(
                AssetId id, System.Threading.CancellationToken cancellationToken = default) where T : Asset
                => System.Threading.Tasks.Task.FromResult(default(AssetHandle<T>));
            public System.Threading.Tasks.Task SaveAsync(Asset assetToSave) => System.Threading.Tasks.Task.CompletedTask;
            public void NotifyExternalOverwrite(AssetId id, Asset? reloaded = null) { }
            public void Replace(AssetId id, Asset asset, string? editorMetadata) => throw new System.NotSupportedException();
            public AssetHandle<T> Register<T>(AssetId id, T asset) where T : Asset => new AssetHandle<T>(id);
            public bool TryGet<T>(AssetHandle<T> handle, out T asset) where T : Asset { asset = null!; return false; }
            public T Get<T>(AssetHandle<T> handle) where T : Asset => throw new KeyNotFoundException();
            public bool TryGetUntyped(AssetHandle handle, out Asset asset) { asset = null!; return false; }
        }

        private static TypeRegistry BuildSchema()
        {
            var vector3 = new ZnStruct
            {
                Id = "Vector3f",
                Name = "Vector3f",
                Fields = new[]
                {
                    new Property { Name = "_x", Type = ZnTypeRef.Float },
                    new Property { Name = "_y", Type = ZnTypeRef.Float },
                },
            };
            var component = new ZnClass { Id = "EntityComponent", Name = "EntityComponent", Fields = Array.Empty<Property>() };
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                BaseId = "EntityComponent",
                Fields = new[] { new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, component, transform });
        }

        private static void Set(ComponentInstance c, string axis, float v) =>
            ((StructValue)c.Values.Field("_translation")!).Fields[axis] = new ScalarValue(v);

        private static double Get(ComponentInstance c, string axis) =>
            ((ScalarValue)((StructValue)c.Values.Field("_translation")!).Field(axis)!).AsDouble();

        /// <summary>ルート(TransformComponent。_x=1,_y=1)だけのテンプレート。</summary>
        private static PrefabAsset MakeTemplate(EntityFactory factory, float x, float y)
        {
            var prefab = new PrefabAsset { Name = "T" };
            prefab.BindSchema(factory.Registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            Set(transform, "_x", x);
            Set(transform, "_y", y);
            root.AddComponent(transform);
            prefab.Entities.Add(root);
            return prefab;
        }

        private static Entity DerivedRoot(LevelAsset level) =>
            level.Entities.Single(e => e.DerivedFrom is PrefabLink);

        [Fact]
        public void Propagate_UpdatesInstances_WithoutReopening_AndKeepsOverrides()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new MutableSource();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, x: 1.0f, y: 1.0f));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);

            // インスタンス側で _y だけ上書きする。
            ComponentInstance live = DerivedRoot(level).Components.Single();
            Set(live, "_y", 50.0f);
            EntityId idBefore = DerivedRoot(level).Id;
            doc.ClearDirty();

            // テンプレート側が _x を変えて保存された。
            source.Set(id, MakeTemplate(factory, x: 9.0f, y: 1.0f));
            var batches = new List<SceneChangeBatch>();
            doc.Changed += batches.Add;
            extension.Propagate(doc, id);

            // テンプレートの変更が反映され、インスタンスの上書きは生き残る。
            ComponentInstance updated = DerivedRoot(level).Components.Single();
            Assert.Equal(9.0, Get(updated, "_x"), 3);
            Assert.Equal(50.0, Get(updated, "_y"), 3);

            // id は保たれる(= 選択も Outliner の展開も SceneSync の id マップも壊れない)。
            Assert.Equal(idBefore, DerivedRoot(level).Id);

            // 1 バッチで届き、delete/create ではなく**値の変更**だけ(churn しない)。
            SceneChangeBatch batch = Assert.Single(batches);
            Assert.True(batch.FromDerived);
            Assert.All(batch.Changes, c => Assert.IsType<SetComponentValuesChange>(c));

            // レベルの保存内容(参照 + 上書き)は変わっていないので dirty にならない。
            Assert.False(doc.IsDirty);
        }

        [Fact]
        public void Propagate_AddsAndRemovesEntities_FromTemplate()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new MutableSource();
            var id = new AssetId(1, 0);
            source.Set(id, MakeTemplate(factory, 0, 0));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);
            Assert.Empty(DerivedRoot(level).Children);

            // テンプレートに子が増えた。
            PrefabAsset grown = MakeTemplate(factory, 0, 0);
            grown.Entities[0].Children.Add(new Entity("NewChild") { Id = new EntityId(2) });
            source.Set(id, grown);
            extension.Propagate(doc, id);

            Entity child = Assert.Single(DerivedRoot(level).Children);
            Assert.Equal("NewChild", child.Name);
            Assert.True(doc.Index.TryGetEntity(child.Id, out _)); // 索引にも入る(選択・同期が効く)

            // テンプレートから子が消えた。
            source.Set(id, MakeTemplate(factory, 0, 0));
            extension.Propagate(doc, id);

            Assert.Empty(DerivedRoot(level).Children);
            Assert.False(doc.Index.TryGetEntity(child.Id, out _));
        }

        /// <summary>
        /// Prefab エディタでの**確定**は、保存を待たずにインスタンスへ届く。保存されたらディスクが真実になる。
        /// </summary>
        [Fact]
        public void TemplateEdit_ReachesInstances_BeforeSave()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new LayeredSource();
            var id = new AssetId(1, 0);
            source.Save(id, MakeTemplate(factory, x: 1.0f, y: 1.0f));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, new UndoRedoHistory(), new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);
            Set(DerivedRoot(level).Components.Single(), "_y", 50.0f); // インスタンス側の上書き
            doc.ClearDirty();

            var assets = new FakeAssetManager();
            var service = new PrefabInstanceService(assets, new FakeScene { Document = doc }, extension, source);

            // Prefab エディタが開いている実体(未保存)。_x を 9 へ確定。
            PrefabAsset editing = MakeTemplate(factory, x: 1.0f, y: 1.0f);
            editing.SetAssetId(id);
            Set(editing.Entities[0].Components.Single(), "_x", 9.0f);
            service.NotifyTemplateEdited(editing, schema);

            ComponentInstance live = DerivedRoot(level).Components.Single();
            Assert.Equal(9.0, Get(live, "_x"), 3);
            Assert.Equal(50.0, Get(live, "_y"), 3); // 上書きは生き残る
            Assert.False(doc.IsDirty);

            // 載るのは確定時点のスナップショット: その後の未確定の変更(ドラッグ途中)は漏れない。
            Set(editing.Entities[0].Components.Single(), "_x", 123.0f);
            extension.Propagate(doc, id);
            Assert.Equal(9.0, Get(DerivedRoot(level).Components.Single(), "_x"), 3);

            // 保存された → ライブ層は外れ、保存内容(ここでは _x=7)が真実になる。上書きはそのまま。
            source.Save(id, MakeTemplate(factory, x: 7.0f, y: 1.0f));
            assets.RaiseSaved(id);
            live = DerivedRoot(level).Components.Single();
            Assert.Equal(7.0, Get(live, "_x"), 3);
            Assert.Equal(50.0, Get(live, "_y"), 3);
        }

        /// <summary>レベルの**保存内容**(永続エンティティ + 拡張ブロブ)を比較できる形へ写す。</summary>
        private static List<string> SavedForm(EntityDocument doc)
        {
            doc.Session.PrepareForSave(); // 保存と同じ位相: 拡張が上書きを diff してブロブを書く
            var lines = new List<string>();
            void Visit(EntityRecord record, int depth)
            {
                lines.Add($"{depth}:{record.Id}:{record.Name}:{record.Visible}");
                foreach (ComponentRecord component in record.Components)
                {
                    lines.Add($"{depth}:c{component.Id}:{component.TypeName}:{Convert.ToBase64String(component.Fields)}");
                }
                foreach (EntityRecord child in record.Children)
                {
                    Visit(child, depth + 1);
                }
            }
            foreach (EntityRecord root in doc.Asset.Persisted)
            {
                Visit(root, 0);
            }
            foreach (DocumentExtensionRecord blob in doc.Asset.Extensions)
            {
                lines.Add($"ext:{blob.Kind}:{Convert.ToBase64String(blob.Data)}");
            }
            lines.Add($"ids:{doc.Asset.EntityIdHighWater}:{doc.Asset.ComponentIdHighWater}");
            return lines;
        }

        /// <summary>
        /// Prefab を編集しても**レベルには影響しない**: 変わるのは派生ツリーの見た目だけで、レベルの保存内容
        /// (参照 + 上書き)・dirty・Undo 履歴はどれも動かない。値の確定 / 構造変更 / 保存の全経路で確認する。
        /// </summary>
        [Fact]
        public void TemplateEdit_DoesNotAffectLevel_SavedContent_Dirty_OrUndo()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new LayeredSource();
            var id = new AssetId(1, 0);
            source.Save(id, MakeTemplate(factory, x: 1.0f, y: 1.0f));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            // レベル自身の永続エンティティ(Prefab と無関係なもの)も置いておく。
            var own = new Entity("Own") { Id = new EntityId(100) };
            ComponentInstance ownTransform = factory.CreateComponent("TransformComponent")!;
            ownTransform.Id = new ComponentId(100);
            Set(ownTransform, "_x", 3.0f);
            own.AddComponent(ownTransform);
            level.Entities.Add(own);

            var undo = new UndoRedoHistory();
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, undo, new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);
            Set(DerivedRoot(level).Components.Single(), "_y", 50.0f); // インスタンス側の上書き

            List<string> savedBefore = SavedForm(doc);
            doc.ClearDirty();
            int historyBefore = undo.History.Count;
            int appliedBefore = undo.AppliedCount;

            var assets = new FakeAssetManager();
            var service = new PrefabInstanceService(assets, new FakeScene { Document = doc }, extension, source);

            void AssertLevelUntouched()
            {
                Assert.False(doc.IsDirty);
                Assert.Equal(historyBefore, undo.History.Count);
                Assert.Equal(appliedBefore, undo.AppliedCount);
                Assert.Equal(savedBefore, SavedForm(doc));
                Assert.False(doc.IsDirty); // 保存形の導出(PrepareForSave)自体も dirty にしない
                Assert.Equal(3.0, Get(level.Entities.Single(e => e.DerivedFrom == null).Components.Single(), "_x"), 3);
            }

            // ① 値の確定(未保存)。インスタンスの見た目は変わるが、レベルは動かない。
            PrefabAsset editing = MakeTemplate(factory, x: 1.0f, y: 1.0f);
            editing.SetAssetId(id);
            Set(editing.Entities[0].Components.Single(), "_x", 9.0f);
            service.NotifyTemplateEdited(editing, schema);
            Assert.Equal(9.0, Get(DerivedRoot(level).Components.Single(), "_x"), 3);
            AssertLevelUntouched();

            // ② 構造変更(テンプレートに子が増えた)。
            editing.Entities[0].Children.Add(new Entity("NewChild") { Id = new EntityId(2) });
            service.NotifyTemplateEdited(editing, schema);
            Assert.Single(DerivedRoot(level).Children);
            AssertLevelUntouched();

            // ③ Prefab の保存。
            source.Save(id, editing);
            assets.RaiseSaved(id);
            Assert.Single(DerivedRoot(level).Children);
            AssertLevelUntouched();
        }

        /// <summary>
        /// レベル上でインスタンスを Delete → Undo で復元できる。間にテンプレートの伝播(確定/保存)が挟まっても、
        /// 復元した個体が次の伝播で消されない(削除は Undo で取り消されたので「削除の上書き」も残らない)。
        /// </summary>
        [Theory]
        [InlineData(false)]
        [InlineData(true)]
        public void DeleteInstance_Undo_Restores_EvenAcrossPropagation(bool propagateWhileDeleted)
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var source = new LayeredSource();
            var id = new AssetId(1, 0);
            source.Save(id, MakeTemplate(factory, x: 1.0f, y: 1.0f));

            var level = new LevelAsset { Name = "L" };
            level.BindSchema(schema);
            var undo = new UndoRedoHistory();
            var extension = new PrefabLevelExtension(source, factory);
            var doc = new EntityDocument(level, undo, new[] { extension });
            extension.Instantiate(doc, id, EntityId.None, 0);
            EntityId root = DerivedRoot(level).Id;

            doc.ApplyLocalChanges(new ISceneChange[] { new DeleteEntity(root) }, "Delete Entity");
            Assert.DoesNotContain(level.Entities, e => e.DerivedFrom is PrefabLink);

            if (propagateWhileDeleted)
            {
                source.Save(id, MakeTemplate(factory, x: 9.0f, y: 1.0f));
                extension.Propagate(doc, id);
            }

            undo.Undo();
            Assert.True(doc.Index.TryGetEntity(root, out _));
            Assert.Equal(root, DerivedRoot(level).Id);

            // 戻った個体は、削除中に届かなかったテンプレート更新へ追い付く(エディタでは PrefabInstanceService が
            // 編集通知の後に呼ぶ)。上書きは増えない = 古い値が「インスタンスの上書き」として焼き付かない。
            extension.RefreshRestored(doc);
            Assert.Equal(propagateWhileDeleted ? 9.0 : 1.0, Get(DerivedRoot(level).Components.Single(), "_x"), 3);
            doc.Session.PrepareForSave();
            Assert.Empty(PrefabLevelExtension.Read(level).Instances.Single().Properties);
            Assert.Empty(PrefabLevelExtension.Read(level).Instances.Single().RemovedEntities);

            // 次の伝播でも生き残り、テンプレートの最新値を受け取る。
            source.Save(id, MakeTemplate(factory, x: 5.0f, y: 1.0f));
            extension.Propagate(doc, id);
            Assert.True(doc.Index.TryGetEntity(root, out _));
            Assert.Equal(5.0, Get(DerivedRoot(level).Components.Single(), "_x"), 3);
        }
    }
}
