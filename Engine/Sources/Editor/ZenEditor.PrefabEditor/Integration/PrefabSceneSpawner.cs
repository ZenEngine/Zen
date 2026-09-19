using System.Linq;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.Prefab;
using ZenEditor.Reflection;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// Prefab アセットのシーンへの実体化(<see cref="ISceneAssetSpawner"/> 実装)。
    /// コンテンツブラウザからアウトライナー/ビューポートへのドロップがここへ届く ——
    /// 受け手側は Prefab を知らず、型 ID('PRFB')でこの実装が拾う。
    /// </summary>
    internal sealed class PrefabSceneSpawner : ISceneAssetSpawner
    {
        private static readonly AssetTypeId PrefabTypeId = AssetTypeId.Of(typeof(Prefab.PrefabAsset));

        private readonly ISceneService _scene;
        private readonly IUndoRedo _undo;
        private readonly PrefabLevelExtension _prefabs;
        private readonly ILogService _log;

        public PrefabSceneSpawner(
            ISceneService scene, IUndoRedo undo, PrefabLevelExtension prefabs, ILogService log)
        {
            _scene = scene;
            _undo = undo;
            _prefabs = prefabs;
            _log = log;
        }

        public bool CanSpawn(AssetTypeId assetTypeId) => assetTypeId == PrefabTypeId;

        public Entity? Spawn(AssetId asset, AssetTypeId assetTypeId, EntityId parent, int index, SpawnPlacement? placement = null)
        {
            if (!CanSpawn(assetTypeId) || _scene.ActiveDocument is not { } document)
            {
                return null;
            }
            try
            {
                // 「負 = 末尾」はこの層で実位置へ直す(文書側の挿入は範囲 clamp のみ=負は先頭になってしまう)。
                if (index < 0)
                {
                    index = parent.IsValid && document.Index.TryGetEntity(parent, out Entity parentEntity)
                        ? parentEntity.Children.Count
                        : document.Asset.Entities.Count;
                }
                using (_undo.BeginScope("Instantiate Prefab"))
                {
                    Entity? root = _prefabs.Instantiate(document, asset, parent, index);
                    // ドロップ位置をルートの translation として上書きする(ランタイムの配置プレビューが
                    // ルート TRS を上書きして表示するのと同じ規約 = プレビューと確定位置が一致する)。
                    // 通常の値編集として適用するので、保存時は Prefab override(疎な差分)に自然に載る。
                    if (root != null && placement is { } at
                        && root.Components.FirstOrDefault(c => c.Type.Name == "TransformComponent") is { } transform)
                    {
                        var values = (StructValue)transform.Values.Clone();
                        var translation = new StructValue();
                        translation.Fields["_x"] = new ScalarValue(at.Translation.X);
                        translation.Fields["_y"] = new ScalarValue(at.Translation.Y);
                        translation.Fields["_z"] = new ScalarValue(at.Translation.Z);
                        values.Fields["_translation"] = translation;
                        document.ApplyLocalChange(new SetComponentValuesChange(root.Id, transform, values));
                    }
                    return root;
                }
            }
            catch (System.Exception e)
            {
                // ドロップ経路は例外を握り潰しがちなので、失敗はここで Output Log へ可視化する。
                _log.Log(LogLevel.Error, $"Prefab のインスタンス化に失敗({asset}): {e}", category: "Prefab");
                return null;
            }
        }
    }
}
