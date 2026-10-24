using System.IO;
using ZenEditor.Primitives;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// Terrain アセットのシーンへの実体化(<see cref="ISceneAssetSpawner"/>)。コンテンツブラウザから
    /// アウトライナー/ビューポートへドロップすると、TransformComponent + TerrainComponent{_terrain} の
    /// エンティティを 1 つ作る(MeshSceneSpawner と同形)。ドロップ位置は地形原点(セクタ (0,0) の角)になる。
    /// </summary>
    internal sealed class TerrainSceneSpawner : ISceneAssetSpawner
    {
        private static readonly AssetTypeId TerrainTypeId = AssetTypeId.Of(typeof(TerrainAsset));

        private readonly ISceneService _scene;
        private readonly IUndoRedo _undo;
        private readonly EntityFactory _factory;
        private readonly IAssetRegistry _registry;
        private readonly ILogService _log;

        public TerrainSceneSpawner(
            ISceneService scene, IUndoRedo undo, EntityFactory factory, IAssetRegistry registry, ILogService log)
        {
            _scene = scene;
            _undo = undo;
            _factory = factory;
            _registry = registry;
            _log = log;
        }

        public bool CanSpawn(AssetTypeId assetTypeId) => assetTypeId == TerrainTypeId;

        public Entity? Spawn(AssetId asset, AssetTypeId assetTypeId, EntityId parent, int index, SpawnPlacement? placement = null)
        {
            if (!CanSpawn(assetTypeId) || _scene.ActiveDocument is not { } document)
            {
                return null;
            }
            ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
            ComponentInstance? terrain = _factory.CreateComponent("TerrainComponent");
            if (transform is null || terrain is null)
            {
                _log.Log(LogLevel.Error,
                    "地形の配置に失敗: スキーマに TransformComponent/TerrainComponent がありません(ランタイムを再ビルドしてください)。",
                    category: "Terrain");
                return null;
            }
            terrain.Values.Fields["_terrain"] = new ScalarValue(asset.ToString());
            if (placement is { } at)
            {
                var translation = new StructValue();
                translation.Fields["_x"] = new ScalarValue(at.Translation.X);
                translation.Fields["_y"] = new ScalarValue(at.Translation.Y);
                translation.Fields["_z"] = new ScalarValue(at.Translation.Z);
                transform.Values.Fields["_translation"] = translation;
            }

            var entity = new Entity
            {
                Id = document.AllocateEntityId(),
                Name = _registry.TryGetAsset(asset, out AssetRecord record)
                    ? Path.GetFileNameWithoutExtension(record.Path)
                    : "Terrain",
                TypeLabel = "TerrainComponent",
            };
            transform.Id = document.AllocateComponentId();
            terrain.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(terrain);
            entity.ActiveComponent = terrain;

            if (index < 0)
            {
                index = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                    ? parentEntity.Children.Count
                    : document.Asset.Entities.Count;
            }
            using (_undo.BeginScope("Place Terrain"))
            {
                document.ApplyLocalChange(new CreateEntity(entity, parent, index));
            }
            return entity;
        }
    }
}
