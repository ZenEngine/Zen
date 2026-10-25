using System;
using System.Collections.Generic;
using System.Linq;
using System.Threading;
using System.Threading.Tasks;
using Xunit;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Mesh;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;

namespace ZenEditor.Tests
{
    /// <summary>
    /// <see cref="MeshSceneSpawner"/>(コンテンツブラウザ → アウトライナー/ビューポートのドロップ実体化)の検証。
    /// StaticMesh は Transform + StaticMeshComponent、SkinnedMesh('MSKN')は
    /// Transform + SkinnedMeshComponent + AnimationComponent を生成する分岐を固定する。
    /// </summary>
    public sealed class MeshSceneSpawnerTests
    {
        private static readonly AssetTypeId StaticMeshTypeId = AssetTypeId.Of(typeof(StaticMeshAsset));
        private static readonly AssetTypeId SkinnedMeshTypeId = AssetTypeId.Of(typeof(SkinnedMeshAsset));

        // C++ SchemaDump 相当のミニスキーマ(配置に関与するコンポーネント型のみ)。
        private const string Json = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"StaticMeshComponent", "id":3, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"SkinnedMeshComponent", "id":4, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"AnimationComponent", "id":5, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"MeshColliderComponent", "id":6, "category":"record", "super":"EntityComponent", "fields":[] }
        ] }
        """;

        // AnimationComponent が無い(古い SchemaDump)場合の縮退確認用。
        private const string JsonWithoutAnimation = """
        { "schemaVersion":1, "types":[
          { "name":"EntityComponent", "id":1, "category":"record", "fields":[] },
          { "name":"TransformComponent", "id":2, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"StaticMeshComponent", "id":3, "category":"record", "super":"EntityComponent", "fields":[] },
          { "name":"SkinnedMeshComponent", "id":4, "category":"record", "super":"EntityComponent", "fields":[] }
        ] }
        """;

        private static (MeshSceneSpawner Spawner, EntityDocument Doc, FakeLog Log) NewSpawner(string schemaJson = Json)
        {
            var doc = new EntityDocument(new LevelAsset { Name = "L" }, new UndoRedoHistory());
            var scene = new FakeScene { Document = doc };
            var factory = new EntityFactory(ReflectionSchemaLoader.LoadFromJson(schemaJson));
            var log = new FakeLog();
            var spawner = new MeshSceneSpawner(scene, new UndoRedoHistory(), factory, new FakeRegistry(), log);
            return (spawner, doc, log);
        }

        [Fact]
        public void CanSpawn_AcceptsStaticAndSkinnedMesh()
        {
            (MeshSceneSpawner spawner, _, _) = NewSpawner();

            Assert.True(spawner.CanSpawn(StaticMeshTypeId));
            Assert.True(spawner.CanSpawn(SkinnedMeshTypeId));
            Assert.False(spawner.CanSpawn(AssetTypeId.Of(typeof(Texture2DAsset))));
        }

        [Fact]
        public void Spawn_Skinned_CreatesSkinnedMeshWithAnimation()
        {
            (MeshSceneSpawner spawner, EntityDocument doc, _) = NewSpawner();
            AssetId asset = AssetId.New();

            Entity? entity = spawner.Spawn(asset, SkinnedMeshTypeId, EntityId.None, index: -1);

            Assert.NotNull(entity);
            Assert.Equal("SkinnedMeshComponent", entity!.TypeLabel);
            Assert.Equal(new[] { "TransformComponent", "SkinnedMeshComponent", "AnimationComponent" },
                entity.Components.Select(c => c.Type.Name));
            // メッシュ参照 = アセット Guid 文字列(AssetReference 編集行と同じ wire 形式)。
            ComponentInstance mesh = entity.Components[1];
            Assert.Equal(asset.ToString(), ((ScalarValue)mesh.Values.Field("_mesh")!).AsString());
            Assert.Same(mesh, entity.ActiveComponent);
            Assert.All(entity.Components, c => Assert.True(c.Id.IsValid));
            Assert.True(doc.Index.TryGetEntity(entity.Id, out _));
        }

        [Fact]
        public void Spawn_Static_HasNoAnimationComponent()
        {
            (MeshSceneSpawner spawner, _, _) = NewSpawner();

            Entity? entity = spawner.Spawn(AssetId.New(), StaticMeshTypeId, EntityId.None, index: -1);

            Assert.NotNull(entity);
            Assert.Equal("StaticMeshComponent", entity!.TypeLabel);
            // 当たり判定は明示 MeshCollider(Collision.md D4)= 配置 1 アクションで 3 コンポーネント。
            Assert.Equal(new[] { "TransformComponent", "StaticMeshComponent", "MeshColliderComponent" },
                entity.Components.Select(c => c.Type.Name));
        }

        [Fact]
        public void Spawn_AppliesPlacementTranslation()
        {
            (MeshSceneSpawner spawner, _, _) = NewSpawner();
            var placement = new SpawnPlacement(new ZenEditor.Mathematics.Vector3(1f, 2f, 3f));

            Entity? entity = spawner.Spawn(AssetId.New(), SkinnedMeshTypeId, EntityId.None, index: -1, placement);

            Assert.NotNull(entity);
            var translation = (StructValue)entity!.Components[0].Values.Field("_translation")!;
            Assert.Equal(1f, ((ScalarValue)translation.Field("_x")!).AsDouble());
            Assert.Equal(2f, ((ScalarValue)translation.Field("_y")!).AsDouble());
            Assert.Equal(3f, ((ScalarValue)translation.Field("_z")!).AsDouble());
        }

        [Fact]
        public void Spawn_Skinned_WithoutAnimationSchema_SpawnsMeshAndWarns()
        {
            (MeshSceneSpawner spawner, _, FakeLog log) = NewSpawner(JsonWithoutAnimation);

            Entity? entity = spawner.Spawn(AssetId.New(), SkinnedMeshTypeId, EntityId.None, index: -1);

            // 縮退は黙らせない: メッシュは配置しつつ AnimationComponent 欠落を警告として残す。
            Assert.NotNull(entity);
            Assert.Equal(new[] { "TransformComponent", "SkinnedMeshComponent" },
                entity!.Components.Select(c => c.Type.Name));
            Assert.Contains(log.Entries, e => e.Level == LogLevel.Warning);
        }

        // ===== テスト用フェイク =====

        private sealed class FakeScene : ISceneService
        {
            public EntityDocument? Document { get; set; }

            public LevelAsset? ActiveScene => Document?.Asset as LevelAsset;
            public EntityDocument? ActiveDocument => Document;
            public AssetId ActiveSceneId => default;
            public Task<bool> OpenSceneAsync(AssetId scene, CancellationToken cancellationToken = default)
                => Task.FromResult(false);
            public System.Threading.Tasks.Task<ZenEditor.Core.Assets.EntityDocument?> PrepareSceneAsync(AssetId scene, System.Threading.CancellationToken cancellationToken = default) => throw new System.NotSupportedException();
            public void ActivateScene(ZenEditor.Core.Assets.EntityDocument document, AssetId scene) => throw new System.NotSupportedException();
            public event Action? ActiveSceneChanged { add { } remove { } }
            public event Action? SceneContentChanged { add { } remove { } }
            public event Action<SceneChangeBatch>? Edited { add { } remove { } }
            public void NewEmptyScene(string name) { }
            public Task<string?> SaveActiveSceneAsAsync(string targetFolderVirtual, string baseName) => Task.FromResult<string?>(null);
            public void NotifyContentChanged() { }
        }

        private sealed class FakeRegistry : IAssetRegistry
        {
            public IEnumerable<AssetRecord> Enumerate() => Array.Empty<AssetRecord>();
            public bool TryGetAsset(string virtualPath, out AssetRecord record) { record = default; return false; }
            public bool TryGetAsset(AssetId id, out AssetRecord record) { record = default; return false; }
        }

        private sealed class FakeLog : ILogService
        {
            public List<(LogLevel Level, string Message)> Entries { get; } = new();

            public int Capacity => int.MaxValue;
            public IReadOnlyList<LogEntry> Snapshot() => Array.Empty<LogEntry>();
            public void Log(LogEntry entry) => Entries.Add((entry.Level, entry.Message));
            public void Log(LogLevel level, string message, string category = "", string source = "Editor")
                => Entries.Add((level, message));
            public void Clear() { }
            public event Action<LogEntry>? Added { add { } remove { } }
            public event Action? Cleared { add { } remove { } }
        }
    }
}
