using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;

namespace ZenEditor.Prefab
{
    /// <summary>
    /// テンプレート(Prefab)の保存を購読し、開いているドキュメントの配置済みインスタンスへ**即座に伝播**する。
    /// レベルを開き直す必要はない。
    ///
    /// <para>
    /// 伝播でレベルは **dirty にならない**(レベルが保存しているのは参照 + 上書きだけで、それは変わっていない)。
    /// 変更は <see cref="EntityDocument.ApplyDerivedChanges"/> 経由なので Undo にも積まれず、Outliner と
    /// SceneSync(= ランタイム)へは通常どおり流れる。
    /// </para>
    /// </summary>
    public sealed class PrefabInstanceService
    {
        private readonly IAssetManager _assets;
        private readonly ISceneService _scene;
        private readonly PrefabLevelExtension _prefabs;

        public PrefabInstanceService(IAssetManager assets, ISceneService scene, PrefabLevelExtension prefabs)
        {
            _assets = assets;
            _scene = scene;
            _prefabs = prefabs;
            _assets.Saved += OnAssetSaved;
        }

        private void OnAssetSaved(AssetId id)
        {
            if (_scene.ActiveDocument is { } document)
            {
                // 対象外の保存(テクスチャ等)は、依存表に無いので Propagate 側で即 return される。
                _prefabs.Propagate(document, id);
            }
        }
    }
}
