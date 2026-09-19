using System.Collections.Generic;
using System.Linq;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Serialization;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Tests
{
    /// <summary>
    /// Level 永続化(Capture/Hydrate + tagged serializer 経由の保存/読込)の往復検証。
    /// エンティティ階層・コンポーネント(型名 + ZTBS fields)・_mesh の guid が保存を跨いで残ること、
    /// 未知のコンポーネント型が無害に skip されることを確認する。
    /// </summary>
    [Collection("SerializationDiagnostics")] // グローバル sink(SerializationDiagnostics.Warn)を触るため直列化
    public sealed class LevelPersistenceTests
    {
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
                    new Property { Name = "_z", Type = ZnTypeRef.Float },
                },
            };
            var spatial = new ZnClass
            {
                Id = "TransformComponent",
                Name = "TransformComponent",
                Fields = new[] { new Property { Name = "_translation", Type = ZnTypeRef.Struct("Vector3f") } },
            };
            var mesh = new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                BaseId = "TransformComponent", // 継承チェーン経由のフィールドも Capture されることの検証を兼ねる
                Fields = new[]
                {
                    new Property
                    {
                        Name = "_mesh",
                        Type = ZnTypeRef.String,
                        Meta = new Dictionary<string, string> { ["AssetTypeId"] = "1213420621" },
                    },
                },
            };
            return new TypeRegistry("test", new ZnType[] { vector3, spatial, mesh });
        }

        [Fact]
        public void SaveAndLoad_RoundTripsEntitiesAndComponents()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var meshId = new AssetId(0x952A4FA3B75C1635UL, 0x9B6B69A65BDE4594UL);

            // オーサリング: root(Sponza) + 子エンティティ。
            var asset = new LevelAsset { Name = "TestLevel" };
            asset.BindSchema(schema);
            ComponentInstance meshComponent = factory.CreateComponent("StaticMeshComponent")!;
            meshComponent.Id = new ComponentId(11);
            meshComponent.Values.Fields["_mesh"] = new ScalarValue(meshId.ToString());
            var root = new Entity("Sponza") { Id = new EntityId(1) };
            root.AddComponent(meshComponent);
            root.Children.Add(new Entity("Child") { Id = new EntityId(2) });
            asset.Entities.Add(root);

            // 保存(実経路と同じ tagged serializer)→ 読込。
            byte[] bytes = new FieldTaggedSerializer().SerializeRuntime(asset);
            var loaded = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(bytes, typeof(LevelAsset));

            // ロード直後は DTO のみ(実体は Hydrate で構築)。
            Assert.Empty(loaded.Entities);
            LevelPersistence.Hydrate(loaded, factory);

            Entity restored = Assert.Single(loaded.Entities);
            Assert.Equal("Sponza", restored.Name);
            Assert.Equal(new EntityId(1), restored.Id);
            Assert.Equal("Child", Assert.Single(restored.Children).Name);

            ComponentInstance component = Assert.Single(restored.Components);
            Assert.Equal("StaticMeshComponent", component.Type.Name);
            Assert.Equal(new ComponentId(11), component.Id);
            Assert.Equal(meshId.ToString(), ((ScalarValue)component.Values.Field("_mesh")!).AsString());

            // Hydrate 後は schema が bind 済み=再保存でも Capture が効く(2周目の往復)。
            byte[] again = new FieldTaggedSerializer().SerializeRuntime(loaded);
            var second = (LevelAsset)new FieldTaggedSerializer().DeserializeRuntime(again, typeof(LevelAsset));
            LevelPersistence.Hydrate(second, factory);
            Assert.Equal(meshId.ToString(),
                ((ScalarValue)Assert.Single(second.Entities).Components.Single().Values.Field("_mesh")!).AsString());
        }

        [Fact]
        public void Hydrate_SkipsUnknownComponentType()
        {
            TypeRegistry schema = BuildSchema();
            var factory = new EntityFactory(schema);
            var asset = new LevelAsset();
            asset.Persisted = new List<EntityRecord>
            {
                new()
                {
                    Id = 1,
                    Name = "E",
                    Components = new List<ComponentRecord>
                    {
                        new() { Id = 2, TypeName = "NoSuchComponent", Fields = System.Array.Empty<byte>() },
                    },
                },
            };

            var warnings = new List<string>();
            SerializationDiagnostics.Reset();
            SerializationDiagnostics.Warn = warnings.Add;
            try
            {
                LevelPersistence.Hydrate(asset, factory);
            }
            finally
            {
                SerializationDiagnostics.Warn = null;
                SerializationDiagnostics.Reset();
            }
            Entity restored = Assert.Single(asset.Entities);
            Assert.Empty(restored.Components); // 未知型は skip(落とさない)

            // skip は黙らない(束 B: 静かな劣化の可視化)。sink はグローバルなので内容で絞る。
            Assert.Single(warnings.FindAll(w => w.Contains("NoSuchComponent", System.StringComparison.Ordinal)));
        }

        // ===== 旧 StaticMeshComponent._collisionEnabled の読み替え(Collision.md §3-6)=====

        /// <summary>旧スキーマ(StaticMesh に _collisionEnabled あり)で record を焼き、新スキーマ(無し + MeshCollider)で読む。</summary>
        private static (TypeRegistry Old, TypeRegistry New) BuildMigrationSchemas()
        {
            var transform = new ZnClass { Id = "TransformComponent", Name = "TransformComponent", Fields = new Property[0] };
            var oldMesh = new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                Fields = new[]
                {
                    new Property { Name = "_mesh", Type = ZnTypeRef.String },
                    new Property { Name = "_collisionEnabled", Type = ZnTypeRef.Bool },
                },
            };
            var newMesh = new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                Fields = new[] { new Property { Name = "_mesh", Type = ZnTypeRef.String } },
            };
            var collider = new ZnClass { Id = "MeshColliderComponent", Name = "MeshColliderComponent", Fields = new Property[0] };
            return (new TypeRegistry("old", new ZnType[] { transform, oldMesh }),
                new TypeRegistry("new", new ZnType[] { transform, newMesh, collider }));
        }

        private static EntityRecord LegacyMeshRecord(TypeRegistry oldSchema, ulong entityId, ulong componentId, bool collisionEnabled)
        {
            var oldFactory = new EntityFactory(oldSchema);
            ComponentInstance mesh = oldFactory.CreateComponent("StaticMeshComponent")!;
            mesh.Values.Fields["_mesh"] = new ScalarValue("mesh");
            mesh.Values.Fields["_collisionEnabled"] = new ScalarValue(collisionEnabled);
            return new EntityRecord
            {
                Id = entityId,
                Name = collisionEnabled ? "Solid" : "Decor",
                Components = new List<ComponentRecord>
                {
                    new() { Id = componentId, TypeName = "TransformComponent", Fields = System.Array.Empty<byte>() },
                    new()
                    {
                        Id = componentId + 1,
                        TypeName = "StaticMeshComponent",
                        Fields = StructValueTaggedCodec.Encode(mesh.Type, mesh.Values, oldSchema),
                    },
                },
            };
        }

        [Fact]
        public void Hydrate_MigratesLegacyCollisionFlagToMeshCollider()
        {
            (TypeRegistry oldSchema, TypeRegistry newSchema) = BuildMigrationSchemas();
            SerializationDiagnostics.Reset();
            var warnings = new List<string>();
            SerializationDiagnostics.Warn = warnings.Add;
            try
            {
                var asset = new LevelAsset();
                asset.Persisted = new List<EntityRecord>
                {
                    LegacyMeshRecord(oldSchema, 1, 10, collisionEnabled: true),
                    LegacyMeshRecord(oldSchema, 2, 20, collisionEnabled: false),
                };
                LevelPersistence.Hydrate(asset, new EntityFactory(newSchema));

                Entity solid = asset.Entities.Single(e => e.Name == "Solid");
                Entity decor = asset.Entities.Single(e => e.Name == "Decor");
                // true → MeshCollider が生え、既存 id と衝突しない id が付く。
                Assert.Equal(new[] { "TransformComponent", "StaticMeshComponent", "MeshColliderComponent" },
                    solid.Components.Select(c => c.Type.Name));
                ComponentInstance collider = solid.Components.Last();
                Assert.True(collider.Id.IsValid);
                Assert.Equal(22UL, collider.Id.Value); // 最大 id(21)+1
                // false → 何も生えない(明示コライダー無し = 当たらない。旧挙動と同じ)。
                Assert.Equal(new[] { "TransformComponent", "StaticMeshComponent" },
                    decor.Components.Select(c => c.Type.Name));
                // 旧フィールドは「未知フィールド」として警告されない(読み替え済み)。移行した旨の警告だけ出る。
                Assert.DoesNotContain(warnings, w => w.Contains("_collisionEnabled") && w.Contains("スキーマに無い"));
                Assert.Contains(warnings, w => w.Contains("MeshColliderComponent"));
            }
            finally
            {
                SerializationDiagnostics.Warn = null;
                SerializationDiagnostics.Reset();
            }
        }

        [Fact]
        public void Hydrate_LegacyCollisionWithoutColliderSchemaLeavesEntityIntact()
        {
            // 古い SchemaDump(MeshColliderComponent が無い)では移行できないが、落とさず警告する。
            (TypeRegistry oldSchema, _) = BuildMigrationSchemas();
            var transform = new ZnClass { Id = "TransformComponent", Name = "TransformComponent", Fields = new Property[0] };
            var newMesh = new ZnClass
            {
                Id = "StaticMeshComponent",
                Name = "StaticMeshComponent",
                Fields = new[] { new Property { Name = "_mesh", Type = ZnTypeRef.String } },
            };
            var noCollider = new TypeRegistry("noCollider", new ZnType[] { transform, newMesh });
            SerializationDiagnostics.Reset();
            var warnings = new List<string>();
            SerializationDiagnostics.Warn = warnings.Add;
            try
            {
                var asset = new LevelAsset();
                asset.Persisted = new List<EntityRecord> { LegacyMeshRecord(oldSchema, 1, 10, collisionEnabled: true) };
                LevelPersistence.Hydrate(asset, new EntityFactory(noCollider));
                Entity solid = Assert.Single(asset.Entities);
                Assert.Equal(new[] { "TransformComponent", "StaticMeshComponent" }, solid.Components.Select(c => c.Type.Name));
                Assert.Contains(warnings, w => w.Contains("移行できません"));
            }
            finally
            {
                SerializationDiagnostics.Warn = null;
                SerializationDiagnostics.Reset();
            }
        }
    }
}
