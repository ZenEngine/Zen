using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// StaticMesh アセットのシーンへの実体化(<see cref="ISceneAssetSpawner"/> 実装)。
    /// コンテンツブラウザからアウトライナー/ビューポートへのドロップで、
    /// TransformComponent + StaticMeshComponent{_mesh} を持つエンティティを 1 つ生成する
    /// (シーンインポート(ImportIntoLevel)が作るノードと同形)。
    /// </summary>
    internal sealed class StaticMeshSceneSpawner : ISceneAssetSpawner
    {
        private static readonly uint StaticMeshTypeId = AssetTypeKey.Of(typeof(StaticMeshAsset));

        private readonly ISceneService _scene;
        private readonly IUndoService _undo;
        private readonly EntityFactory _factory;
        private readonly IAssetRegistry _registry;
        private readonly ILogService _log;

        public StaticMeshSceneSpawner(
            ISceneService scene, IUndoService undo, EntityFactory factory, IAssetRegistry registry, ILogService log)
        {
            _scene = scene;
            _undo = undo;
            _factory = factory;
            _registry = registry;
            _log = log;
        }

        public bool CanSpawn(uint assetTypeId) => assetTypeId == StaticMeshTypeId;

        public Entity? Spawn(AssetId asset, uint assetTypeId, EntityId parent, int index, SpawnPlacement? placement = null)
        {
            if (!CanSpawn(assetTypeId) || _scene.ActiveDocument is not { } document)
            {
                return null;
            }
            ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
            ComponentInstance? meshComponent = _factory.CreateComponent("StaticMeshComponent");
            if (transform is null || meshComponent is null)
            {
                _log.Log(LogLevel.Error,
                    "StaticMesh の配置に失敗: スキーマに TransformComponent/StaticMeshComponent がありません。",
                    category: "Mesh");
                return null;
            }

            // マテリアルは焼かない: slot 対応はメッシュヘッダが真実で、ランタイムが既定を自動で貼る
            // (シーンインポートと同じ方針)。_overrideMaterials は差分専用に空けておく。
            meshComponent.Values.Fields["_mesh"] = new ScalarValue(asset.ToString());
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
                    : "StaticMesh",
                TypeLabel = "StaticMeshComponent",
            };
            transform.Id = document.AllocateComponentId();
            meshComponent.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(meshComponent);
            entity.ActiveComponent = meshComponent;

            // 「負 = 末尾」はこの層で実位置へ直す(文書側の挿入は範囲 clamp のみ=負は先頭になってしまう)。
            if (index < 0)
            {
                index = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                    ? parentEntity.Children.Count
                    : document.Asset.Entities.Count;
            }
            using (_undo.BeginScope("Place Static Mesh"))
            {
                document.ApplyLocalChange(new CreateEntity(entity, parent, index));
            }
            return entity;
        }
    }
}
