using System;
using System.Collections.Generic;
using System.Linq;
using Avalonia.Controls;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.ViewModels;
using ZenEditor.Prefab;
using ZenEditor.PrefabEditor.Integration;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.UndoRedo;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Prefab エディタの中のネスト Prefab。Prefab エディタはレベルと同じ EntityDocument を使うが、以前は
    /// 拡張を渡していなかった(ネストが実体化されない)うえ、詳細パネルの上書き結線が本体パネル固定だった
    /// (上書きが記録も表示もされない)。ここはその 2 点と、確定時のライブ像/伝播がネストにも効くことを固定する。
    /// </summary>
    public sealed class PrefabEditorNestedTests
    {
        private sealed class NullEditors : IPropertyEditorRegistry
        {
            public Control? Create(PropertyHandle handle) => null;
        }

        /// <summary>保存済み + 編集中(ライブ)の 2 層(PrefabSource と同じ優先順位)。</summary>
        private sealed class LayeredSource : IPrefabSource
        {
            private readonly Dictionary<AssetId, PrefabAsset> _saved = new();
            private readonly Dictionary<AssetId, PrefabAsset> _live = new();

            public void Save(AssetId id, PrefabAsset prefab) => _saved[id] = prefab;

            public PrefabAsset? Load(AssetId id) =>
                _live.TryGetValue(id, out PrefabAsset? live) ? live : _saved.TryGetValue(id, out PrefabAsset? p) ? p : null;

            public PrefabAsset? Live(AssetId id) => _live.TryGetValue(id, out PrefabAsset? live) ? live : null;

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

        private sealed class NoScene : ISceneService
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

        // ===== スキーマ / テンプレート =====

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

        private static void SetX(ComponentInstance c, float v) =>
            ((StructValue)c.Values.Field("_translation")!).Fields["_x"] = new ScalarValue(v);

        private static double GetX(ComponentInstance c) =>
            ((ScalarValue)((StructValue)c.Values.Field("_translation")!).Field("_x")!).AsDouble();

        /// <summary>内側 Prefab: ルート(TransformComponent。_x = <paramref name="x"/>)だけ。</summary>
        private static PrefabAsset MakeInner(EntityFactory factory, float x)
        {
            var prefab = new PrefabAsset { Name = "Inner" };
            prefab.BindSchema(factory.Registry);
            var root = new Entity("Root") { Id = new EntityId(1) };
            ComponentInstance transform = factory.CreateComponent("TransformComponent")!;
            transform.Id = new ComponentId(1);
            SetX(transform, x);
            root.AddComponent(transform);
            prefab.Entities.Add(root);
            return prefab;
        }

        /// <summary>外側 Prefab: 自分のルート(id 10)+ その下に内側 Prefab のインスタンス(instance id 5)。</summary>
        private static PrefabAsset MakeOuter(TypeRegistry schema, AssetId inner)
        {
            var outer = new PrefabAsset { Name = "Outer" };
            outer.BindSchema(schema);
            outer.Entities.Add(new Entity("OuterRoot") { Id = new EntityId(10) });
            var nested = new PrefabInstanceRecord
            {
                InstanceId = 5,
                PrefabLow = inner.Low,
                PrefabHigh = inner.High,
                ParentEntityId = 10,
            };
            outer.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = PrefabLevelExtension.ExtensionKind,
                Data = new FieldTaggedSerializer().SerializeRuntime(new PrefabExtensionData { Instances = { nested } }),
            });
            return outer;
        }

        private sealed class Fixture
        {
            public Fixture()
            {
                Schema = BuildSchema();
                Factory = new EntityFactory(Schema);
                Source = new LayeredSource();
                InnerId = new AssetId(1, 0);
                OuterId = new AssetId(2, 0);
                Source.Save(InnerId, MakeInner(Factory, x: 1.0f));
                Extension = new PrefabLevelExtension(Source, Factory);
                Outer = MakeOuter(Schema, InnerId);
                Outer.SetAssetId(OuterId);
                History = new UndoRedoHistory();
                // Prefab エディタと同じ: Prefab 資産のドキュメントに拡張を渡す。
                Document = new EntityDocument(Outer, History, new[] { Extension });
            }

            public TypeRegistry Schema { get; }
            public EntityFactory Factory { get; }
            public LayeredSource Source { get; }
            public AssetId InnerId { get; }
            public AssetId OuterId { get; }
            public PrefabLevelExtension Extension { get; }
            public PrefabAsset Outer { get; }
            public UndoRedoHistory History { get; }
            public EntityDocument Document { get; }

            /// <summary>外側ルートの下に展開された、内側 Prefab のルート(派生個体)。</summary>
            public Entity InnerRoot => Outer.Entities.Single(e => e.Name == "OuterRoot").Children.Single();

            public DetailPanelViewModel Panel(Entity entity)
            {
                var panel = new DetailPanelViewModel(History, Schema, new SelectionService(),
                    editors: new NullEditors(), document: Document);
                PrefabDetailBinding.Attach(panel, Extension);
                panel.SetEntity(entity);
                return panel;
            }
        }

        private static PropertyHandle Translation(DetailPanelViewModel panel) =>
            panel.Rows.Single(row => row.Handle?.Desc.Name == "_translation").Handle!;

        private static StructValue Vec(float x, float y)
        {
            var v = new StructValue();
            v.Fields["_x"] = new ScalarValue(x);
            v.Fields["_y"] = new ScalarValue(y);
            return v;
        }

        // ===== 実体化 =====

        [Fact]
        public void PrefabDocument_WithExtension_MaterializesTheNestedInstance()
        {
            var fx = new Fixture();

            Entity inner = fx.InnerRoot;
            Assert.Equal("Root", inner.Name);
            var link = Assert.IsType<PrefabLink>(inner.DerivedFrom);
            Assert.Equal(5UL, link.InstanceId);
            Assert.Equal(1.0, GetX(inner.Components.Single()), 3);
            Assert.True(fx.Document.Index.TryGetEntity(inner.Id, out _)); // 索引にも載る(選択・ピッキングの前提)
        }

        // ===== 詳細パネル(窓ローカル)での上書き =====

        [Fact]
        public void EditingNestedComponent_ThroughPanel_RecordsOverride_MarksDirty_AndKeepsTemplateBaseline()
        {
            var fx = new Fixture();
            Entity inner = fx.InnerRoot;
            ComponentInstance transform = inner.Components.Single();
            var link = (PrefabLink)transform.DerivedFrom!;
            using DetailPanelViewModel panel = fx.Panel(inner);
            var target = new ComponentPropertyTarget(fx.Document, inner.Id, transform); // パネルが組む対象と同じもの
            fx.Document.ClearDirty();

            Assert.False(fx.Extension.IsOverridden(fx.Document, link, "_translation"));
            Assert.Equal(false, panel.IsOverridden!(target, "_translation"));

            Translation(panel).Set(Vec(99, 0));

            Assert.Equal(99.0, GetX(transform), 3);
            Assert.True(fx.Document.IsDirty); // 値の編集は文書の編集入口で確定する(ホストの結線に依らない)
            Assert.True(fx.Extension.IsOverridden(fx.Document, link, "_translation")); // 上書きとして記録された
            Assert.Equal(true, panel.IsOverridden!(target, "_translation"));
            // 元の値 = テンプレート値(1)。行の変更マーク/Reset の基準。
            var baseline = Assert.IsType<StructValue>(
                panel.Baseline!(target, new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") }));
            Assert.Equal(1.0, ((ScalarValue)baseline.Field("_x")!).AsDouble(), 3);
        }

        [Fact]
        public void PanelRemove_OfANestedComponent_IsHiddenAndRefused_WithThePrefabEditorRule()
        {
            var fx = new Fixture();
            Entity inner = fx.InnerRoot;
            ComponentInstance transform = inner.Components.Single();
            using var panel = new DetailPanelViewModel(fx.History, fx.Schema, new SelectionService(),
                editors: new NullEditors(), document: fx.Document)
            {
                CanRemoveComponent = static (_, component) => ZenEditor.PrefabEditor.ViewModels.PrefabEditorViewModel.CanRemoveComponent(component),
            };
            panel.SetEntity(inner);
            int applied = fx.History.AppliedCount;

            // 削除ボタンを出さないだけでなく、コマンドを直接叩いても消えない(表示と実行が同じ判定)。
            Assert.All(panel.Rows.Where(r => r.Kind == DetailRowKind.ComponentHeader), r => Assert.False(r.CanRemoveComponent));
            panel.RemoveComponentCommand.Execute(transform);

            Assert.Same(transform, inner.Components.Single());
            Assert.Equal(applied, fx.History.AppliedCount);
        }

        [Fact]
        public void RevertThroughPanel_ClearsTheOverride()
        {
            var fx = new Fixture();
            Entity inner = fx.InnerRoot;
            ComponentInstance transform = inner.Components.Single();
            var link = (PrefabLink)transform.DerivedFrom!;
            using DetailPanelViewModel panel = fx.Panel(inner);
            var target = new ComponentPropertyTarget(fx.Document, inner.Id, transform);
            Translation(panel).Set(Vec(99, 0));
            Assert.True(fx.Extension.IsOverridden(fx.Document, link, "_translation"));

            panel.Revert!(target, "_translation", () => Translation(panel).Set(Vec(1, 0)));

            Assert.False(fx.Extension.IsOverridden(fx.Document, link, "_translation"));
            Assert.Equal(1.0, GetX(transform), 3);
        }

        [Fact]
        public void DetachingTheBinding_StopsRefreshingThePanel()
        {
            var fx = new Fixture();
            using DetailPanelViewModel panel = new(fx.History, fx.Schema, new SelectionService(),
                editors: new NullEditors(), document: fx.Document);
            IDisposable binding = PrefabDetailBinding.Attach(panel, fx.Extension);
            Assert.NotNull(panel.IsOverridden);

            binding.Dispose();

            Assert.Null(panel.IsOverridden);
            Assert.Null(panel.Baseline);
            Assert.Null(panel.Revert);
        }

        // ===== 配置(Prefab エディタへのドロップ = ネストを作る) =====

        [Fact]
        public void InstantiatingIntoPrefabDocument_AddsANestedInstance_ThatSavesAsARecord()
        {
            var fx = new Fixture();
            Entity outerRoot = fx.Outer.Entities.Single(e => e.Name == "OuterRoot");
            Assert.Single(outerRoot.Children); // 既存のネスト 1 つ

            Entity? placed = fx.Extension.Instantiate(fx.Document, fx.InnerId, outerRoot.Id, outerRoot.Children.Count);

            Assert.NotNull(placed);
            Assert.Equal(2, outerRoot.Children.Count);
            Assert.Same(placed, outerRoot.Children[1]);
            Assert.True(fx.Document.IsDirty);
            Assert.True(fx.History.CanUndo); // 1 Undo エントリ

            // 保存の永続形: 参照(レコード)だけが増え、派生個体そのものは書かれない。
            fx.Document.Session.PrepareForSave();
            IReadOnlyList<PrefabInstanceRecord> saved = PrefabLevelExtension.Read(fx.Outer).Instances;
            Assert.Equal(2, saved.Count);
            PrefabInstanceRecord added = saved.Single(i => i.InstanceId != 5);
            Assert.Equal(fx.InnerId, new AssetId(added.PrefabLow, added.PrefabHigh));
            Assert.Equal(10UL, added.ParentEntityId);
            Assert.Single(LevelPersistence.Capture(fx.Outer, fx.Schema));

            fx.History.Undo();
            Assert.Single(outerRoot.Children);
        }

        [Fact]
        public void DependenciesOf_ExposeWhatAnInstanceReads_ForTheSelfNestingGuard()
        {
            var fx = new Fixture();
            // 内側 Prefab を丸ごと含む「外側を含む Prefab」= これを外側に置くと間接循環。
            var wrapperId = new AssetId(3, 0);
            fx.Source.Save(wrapperId, MakeOuter(fx.Schema, fx.OuterId));
            fx.Source.Save(fx.OuterId, MakeOuter(fx.Schema, fx.InnerId)); // 実機では外側もディスクにある(保存済み)
            Entity outerRoot = fx.Outer.Entities.Single(e => e.Name == "OuterRoot");

            Entity? placed = fx.Extension.Instantiate(fx.Document, wrapperId, outerRoot.Id, outerRoot.Children.Count);

            Assert.NotNull(placed); // マージは循環検出で止まる(ハングしない)が、置かれてしまう
            var link = (PrefabLink)placed!.DerivedFrom!;
            IReadOnlySet<AssetId> deps = fx.Extension.DependenciesOf(fx.Document, link.InstanceId);
            Assert.Contains(wrapperId, deps);
            Assert.Contains(fx.OuterId, deps); // ← Prefab エディタはこれを見て配置を取り消す
        }

        // ===== 配置の取り除き(Unity: ネストは丸ごとしか消せない) =====

        [Fact]
        public void IsInstanceRoot_IsTrueOnlyForThePlacementItself()
        {
            var fx = new Fixture();
            Entity outerRoot = fx.Outer.Entities.Single(e => e.Name == "OuterRoot");
            Entity inner = fx.InnerRoot;

            Assert.False(PrefabLevelExtension.IsInstanceRoot(fx.Document, outerRoot)); // 永続(派生でない)
            Assert.True(PrefabLevelExtension.IsInstanceRoot(fx.Document, inner));      // 配置そのもの
        }

        [Fact]
        public void RemovingTheInstance_DropsTheRecord_AndUndoBringsItBack()
        {
            var fx = new Fixture();
            Entity outerRoot = fx.Outer.Entities.Single(e => e.Name == "OuterRoot");
            var link = (PrefabLink)fx.InnerRoot.DerivedFrom!;

            Assert.True(fx.Extension.RemoveInstance(fx.Document, link.InstanceId));

            Assert.Empty(outerRoot.Children);
            Assert.Empty(fx.Extension.Instances(fx.Document));
            fx.Document.Session.PrepareForSave();
            // DeleteEntity だけだと「ルートを削除した上書き」付きのレコードが残る。配置の取り除きは記録ごと消える。
            Assert.Empty(PrefabLevelExtension.Read(fx.Outer).Instances);

            fx.History.Undo();
            Assert.Single(outerRoot.Children);
            Assert.Single(fx.Extension.Instances(fx.Document));
            Assert.Equal(1.0, GetX(fx.InnerRoot.Components.Single()), 3);
        }

        [Fact]
        public void OutlinerDelete_OfAPlacedPrefabInALevel_DropsTheRecord_NotJustTheEntities()
        {
            var fx = new Fixture();
            var level = new LevelAsset { Name = "L" };
            level.BindSchema(fx.Schema);
            var history = new UndoRedoHistory();
            var doc = new EntityDocument(level, history, new[] { fx.Extension });
            Entity placed = fx.Extension.Instantiate(doc, fx.InnerId, EntityId.None, 0)!;
            Assert.Single(fx.Extension.Instances(doc));
            var outliner = new SceneOutlinerDataSource(new NoScene { Document = doc }, new SelectionService(history));

            outliner.DeleteEntities(new[] { placed }); // Outliner / グローバル Delete と同じ入口

            Assert.Empty(level.Entities);
            Assert.Empty(fx.Extension.Instances(doc)); // レコードごと消える(「ルート削除の上書き」で残らない)
            doc.Session.PrepareForSave();
            Assert.Empty(PrefabLevelExtension.Read(level).Instances);

            history.Undo(); // 1 Undo で個体もレコードも戻る
            Assert.Single(level.Entities);
            Assert.Single(fx.Extension.Instances(doc));
        }

        [Fact]
        public void DeleteChangesFor_OrdinaryForPersisted_InstanceRemovalForPlacementRoot()
        {
            var fx = new Fixture();
            Entity inner = fx.InnerRoot; // 外側インスタンスの所有物(ネストのルート)= 配置そのものではない

            // 外側から見ればインスタンスの内側なので、拡張は関与しない = 通常の DeleteEntity。
            IReadOnlyList<ISceneChange> changes = fx.Document.DeleteChangesFor(
                fx.Outer.Entities.Single(e => e.Name == "OuterRoot"));
            Assert.IsType<DeleteEntity>(Assert.Single(changes));
            Assert.True(PrefabLevelExtension.IsInstanceRoot(fx.Document, inner));
            Assert.Equal(2, fx.Document.DeleteChangesFor(inner).Count); // 配置ルート = 削除 + 登録解除
        }

        [Fact]
        public void FindOwning_ResolvesTheDocumentOfADerivedEntity()
        {
            var fx = new Fixture();

            Assert.Same(fx.Document, EntityDocument.FindOwning(fx.InnerRoot));
            Assert.Null(EntityDocument.FindOwning(new Entity("stray") { Id = fx.InnerRoot.Id }));
        }

        // ===== 確定時のライブ像 / 伝播 =====

        [Fact]
        public void TemplateEditFromDocument_CarriesNestedOverrideIntoTheLiveSnapshot()
        {
            var fx = new Fixture();
            var service = new PrefabInstanceService(new FakeAssetManager(), new NoScene(), fx.Extension, fx.Source);
            Entity inner = fx.InnerRoot;
            using DetailPanelViewModel panel = fx.Panel(inner);
            Translation(panel).Set(Vec(99, 0)); // 外側 Prefab の中で、ネストの値を上書き

            service.NotifyTemplateEdited(fx.Document, fx.Schema); // Prefab エディタの確定

            PrefabAsset live = Assert.IsType<PrefabAsset>(fx.Source.Live(fx.OuterId));
            PrefabInstanceRecord nested = Assert.Single(PrefabLevelExtension.Read(live).Instances);
            Assert.Equal(5UL, nested.InstanceId);
            Assert.Contains(nested.Properties, p => p.Field.StartsWith("_translation", StringComparison.Ordinal));
            // 永続部は派生(ネストの展開結果)を含まない = 参照 + 差分だけ。
            Assert.Single(live.Persisted);
        }

        [Fact]
        public void SavingTheInnerPrefab_PropagatesIntoTheTrackedOuterDocument()
        {
            var fx = new Fixture();
            var assets = new FakeAssetManager();
            var service = new PrefabInstanceService(assets, new NoScene(), fx.Extension, fx.Source);
            service.Track(fx.Document); // Prefab エディタが開いている外側ドキュメント
            Assert.Equal(1.0, GetX(fx.InnerRoot.Components.Single()), 3);

            fx.Source.Save(fx.InnerId, MakeInner(fx.Factory, x: 7.0f)); // 内側 Prefab が保存された
            assets.RaiseSaved(fx.InnerId);

            Assert.Equal(7.0, GetX(fx.InnerRoot.Components.Single()), 3);

            service.Untrack(fx.Document);
            fx.Source.Save(fx.InnerId, MakeInner(fx.Factory, x: 8.0f));
            assets.RaiseSaved(fx.InnerId);
            Assert.Equal(7.0, GetX(fx.InnerRoot.Components.Single()), 3); // 閉じた窓には届かない
        }
    }
}
