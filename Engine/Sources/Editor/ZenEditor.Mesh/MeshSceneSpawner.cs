using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.Mesh
{
    /// <summary>
    /// メッシュアセット(StaticMesh/SkinnedMesh)のシーンへの実体化(<see cref="ISceneAssetSpawner"/> 実装)。
    /// コンテンツブラウザからアウトライナー/ビューポートへのドロップで、
    /// StaticMesh は TransformComponent + StaticMeshComponent{_mesh}、
    /// SkinnedMesh は TransformComponent + SkinnedMeshComponent{_mesh} + AnimationComponent
    /// を持つエンティティを 1 つ生成する(シーンインポート(ImportIntoLevel)が作るノードと同形)。
    /// </summary>
    internal sealed class MeshSceneSpawner : ISceneAssetSpawner
    {
        private static readonly AssetTypeId StaticMeshTypeId = AssetTypeId.Of(typeof(StaticMeshAsset));
        private static readonly AssetTypeId SkinnedMeshTypeId = AssetTypeId.Of(typeof(SkinnedMeshAsset));

        private readonly ISceneService _scene;
        private readonly IUndoRedo _undo;
        private readonly EntityFactory _factory;
        private readonly IAssetRegistry _registry;
        private readonly ILogService _log;

        public MeshSceneSpawner(
            ISceneService scene, IUndoRedo undo, EntityFactory factory, IAssetRegistry registry, ILogService log)
        {
            _scene = scene;
            _undo = undo;
            _factory = factory;
            _registry = registry;
            _log = log;
        }

        public bool CanSpawn(AssetTypeId assetTypeId) =>
            assetTypeId == StaticMeshTypeId || assetTypeId == SkinnedMeshTypeId;

        public Entity? Spawn(AssetId asset, AssetTypeId assetTypeId, EntityId parent, int index, SpawnPlacement? placement = null)
        {
            if (!CanSpawn(assetTypeId) || _scene.ActiveDocument is not { } document)
            {
                return null;
            }
            bool skinned = assetTypeId == SkinnedMeshTypeId;
            string meshTypeName = skinned ? "SkinnedMeshComponent" : "StaticMeshComponent";
            ComponentInstance? transform = _factory.CreateComponent("TransformComponent");
            ComponentInstance? meshComponent = _factory.CreateComponent(meshTypeName);
            if (transform is null || meshComponent is null)
            {
                _log.Log(LogLevel.Error,
                    $"メッシュの配置に失敗: スキーマに TransformComponent/{meshTypeName} がありません。",
                    category: "Mesh");
                return null;
            }
            // SkinnedMesh はアニメ再生の入口(AnimationComponent)を併設する。クリップ未設定の間は
            // バインドポーズ相当で描画される(クリップは DetailPanel で後から割り当てる)。
            ComponentInstance? animation = skinned ? _factory.CreateComponent("AnimationComponent") : null;
            if (skinned && animation is null)
            {
                _log.Log(LogLevel.Warning,
                    "スキーマに AnimationComponent がありません: SkinnedMesh をアニメなしで配置します。",
                    category: "Mesh");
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
                    : (skinned ? "SkinnedMesh" : "StaticMesh"),
                TypeLabel = meshTypeName,
            };
            // 当たり判定は明示の MeshCollider(Collision.md D4/§4-3)。StaticMesh 配置は
            // Transform + StaticMesh + MeshCollider{AssetDefault} を 1 アクションで置く(操作回数は変わらない)。
            ComponentInstance? collider = skinned ? null : _factory.CreateComponent("MeshColliderComponent");
            transform.Id = document.AllocateComponentId();
            meshComponent.Id = document.AllocateComponentId();
            entity.AddComponent(transform);
            entity.AddComponent(meshComponent);
            if (collider is not null)
            {
                collider.Id = document.AllocateComponentId();
                entity.AddComponent(collider);
            }
            if (animation is not null)
            {
                animation.Id = document.AllocateComponentId();
                entity.AddComponent(animation);
            }
            entity.ActiveComponent = meshComponent;

            // 「負 = 末尾」はこの層で実位置へ直す(文書側の挿入は範囲 clamp のみ=負は先頭になってしまう)。
            if (index < 0)
            {
                index = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                    ? parentEntity.Children.Count
                    : document.Asset.Entities.Count;
            }
            using (_undo.BeginScope(skinned ? "Place Skinned Mesh" : "Place Static Mesh"))
            {
                document.ApplyLocalChange(new CreateEntity(entity, parent, index));
            }
            return entity;
        }
    }
}
