using System;
using System.Collections.Generic;
using System.Linq;
using System.Text;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// ドキュメント拡張(<see cref="IEntityDocumentExtension"/>)の継ぎ目 —— Prefab がこの上に載る。
    ///
    /// 検証する契約:
    /// <list type="bullet">
    /// <item>**派生エンティティは永続化されない**(所有者がブロブから作り直す)</item>
    /// <item>**hydrate の順序**: ID seed(永続のみ)→ 拡張の実体化 → 索引再構築</item>
    /// <item>**保存の順序**: PrepareForSave(拡張が退避)→ 直列化(派生を除外)</item>
    /// <item>拡張が 1 つも無ければ、既存レベルの保存内容は**バイト単位で不変**</item>
    /// </list>
    /// </summary>
    public sealed class EntityDocumentExtensionTests
    {
        private static TypeRegistry BuildSchema()
        {
            var transform = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                Fields = new[] { new Property { Name = "_name", Type = ZnTypeRef.String } },
            };
            return new TypeRegistry("test", new ZnType[] { transform });
        }

        /// <summary>ブロブ(= エンティティ名の一覧)から派生エンティティを生やすだけの最小の拡張。</summary>
        private sealed class FakeExtension : IEntityDocumentExtension
        {
            public string Kind => "fake";

            /// <summary>Hydrate 時に採番された派生 id(seed の順序検証用)。</summary>
            public List<EntityId> DerivedIds { get; } = new();

            public int CaptureCount { get; private set; }

            public void Hydrate(EntityDocument document, byte[]? data)
            {
                if (data == null)
                {
                    return;
                }
                foreach (string name in Encoding.UTF8.GetString(data).Split(';', StringSplitOptions.RemoveEmptyEntries))
                {
                    var entity = new Entity(name)
                    {
                        Id = document.AllocateEntityId(), // seed 済みの allocator から採る
                        DerivedFrom = this,               // ★ 派生マーカ(これが永続化を止める)
                    };
                    DerivedIds.Add(entity.Id);
                    document.Asset.Entities.Add(entity);
                }
            }

            public byte[]? Capture(EntityDocument document)
            {
                CaptureCount++;
                // 現在の派生ツリーからブロブを作り直す(= 上書きの退避に相当)。
                string joined = string.Join(";", document.Asset.Entities
                    .Where(e => ReferenceEquals(e.DerivedFrom, this))
                    .Select(e => e.Name));
                return joined.Length == 0 ? null : Encoding.UTF8.GetBytes(joined);
            }
        }

        [Fact]
        public void Hydrate_MaterializesDerived_AfterIdSeed_AndBeforeIndexRebuild()
        {
            var asset = new LevelAsset { Name = "L" };
            asset.Entities.Add(new Entity("persisted") { Id = new EntityId(7) }); // 永続 id は 7
            asset.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = "fake",
                Data = Encoding.UTF8.GetBytes("derivedA;derivedB"),
            });

            var extension = new FakeExtension();
            var doc = new EntityDocument(asset, new UndoRedoHistory(), new[] { extension });

            // ① seed は永続ツリーだけを見て先に走る → 派生 id は永続 id(7)の上から採られる。
            Assert.Equal(new[] { new EntityId(8), new EntityId(9) }, extension.DerivedIds);

            // ② 索引の再構築は実体化の後 → 派生も索引に入っている(選択・ピッキングが効く)。
            Assert.True(doc.Index.TryGetEntity(new EntityId(8), out Entity derived));
            Assert.Equal("derivedA", derived.Name);
            Assert.Equal(3, doc.Index.EntityCount);
        }

        [Fact]
        public void Save_CapturesExtensionBlob_AndOmitsDerivedFromPersistedTree()
        {
            TypeRegistry schema = BuildSchema();
            var asset = new LevelAsset { Name = "L" };
            asset.BindSchema(schema);
            asset.Entities.Add(new Entity("persisted") { Id = new EntityId(1) });
            asset.Extensions.Add(new DocumentExtensionRecord
            {
                Kind = "fake",
                Data = Encoding.UTF8.GetBytes("derivedA"),
            });

            var extension = new FakeExtension();
            var doc = new EntityDocument(asset, new UndoRedoHistory(), new[] { extension });
            Assert.Equal(2, asset.Entities.Count); // 永続 1 + 派生 1

            // 派生エンティティを編集する(= インスタンスの上書きに相当)。
            doc.Asset.Entities.Single(e => e.DerivedFrom != null).Name = "derivedA-edited";

            // 保存の直前フック。AssetManager.SaveAsync がシリアライズ前に必ず呼ぶ契約。
            doc.Session.PrepareForSave();
            Assert.Equal(1, extension.CaptureCount);

            // ① 拡張が退避したブロブに編集が入っている。
            DocumentExtensionRecord blob = Assert.Single(asset.Extensions);
            Assert.Equal("derivedA-edited", Encoding.UTF8.GetString(blob.Data));

            // ② 永続ツリーには派生が入っていない(マージ結果を焼かない = 伝播できる状態を保つ)。
            EntityRecord persisted = Assert.Single(asset.Persisted);
            Assert.Equal("persisted", persisted.Name);
        }

        [Fact]
        public void Save_WithoutExtensions_ProducesIdenticalBytes()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);

            var asset = new LevelAsset { Name = "L" };
            asset.BindSchema(schema);
            var entity = new Entity("a") { Id = new EntityId(1) };
            ComponentInstance component = factory.CreateComponent("TransformComponent")!;
            component.Id = new ComponentId(2);
            entity.AddComponent(component);
            asset.Entities.Add(entity);

            // 保存はドキュメント経由(採番上限を書き込むのは EntityDocument = 保存の直前。素の asset の直列化とは 1 回目だけ異なる)。
            new EntityDocument(asset, new UndoRedoHistory()).Session.PrepareForSave();
            byte[] first = new FieldTaggedSerializer().SerializeRuntime(asset);

            // 拡張ゼロなら Extensions は既定(空)のまま = payload に現れず、往復でバイトが変わらない。
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(first, typeof(LevelAsset));
            EntityAssetPersistence.Hydrate(loaded, factory);
            var doc = new EntityDocument(loaded, new UndoRedoHistory());
            doc.Session.PrepareForSave();
            byte[] second = new FieldTaggedSerializer().SerializeRuntime(loaded);

            Assert.Equal(first, second);
            Assert.Empty(loaded.Extensions);
        }
    }
}
