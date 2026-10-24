using System;
using System.IO;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Prefab;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>
    /// アウトライナーの Prefab インスタンス行のダブルクリック → Prefab エディタを開く配線。
    /// Outliner は entity を publish するだけ(<see cref="IEntityActivationService"/>)なので、
    /// 「派生マーカが <see cref="PrefabLink"/> か」の判定と AssetId 解決はこちら(Prefab を知る側)が担う。
    /// 開く経路はコンテンツブラウザのダブルクリックと同じ <see cref="IAssetEditorService"/>。
    /// </summary>
    public sealed class PrefabInstanceOpenContribution : IModuleContribution
    {
        private readonly IEntityActivationService _activation;
        private readonly Core.Services.ISceneService _scene;
        private readonly Prefab.PrefabLevelExtension _prefabs;
        private readonly IAssetRegistry _registry;
        private readonly IAssetTypeRegistry _types;
        private readonly IAssetEditorService _editors;
        private readonly ILogService _log;

        public PrefabInstanceOpenContribution(
            IEntityActivationService activation,
            Core.Services.ISceneService scene,
            Prefab.PrefabLevelExtension prefabs,
            IAssetRegistry registry,
            IAssetTypeRegistry types,
            IAssetEditorService editors,
            ILogService log)
        {
            _activation = activation;
            _scene = scene;
            _prefabs = prefabs;
            _registry = registry;
            _types = types;
            _editors = editors;
            _log = log;
        }

        public void Contribute() => _activation.Activated += OnActivated;

        private async void OnActivated(Entity entity)
        {
            // インスタンス由来の entity(ルート/子孫とも)は DerivedFrom に PrefabLink を持つ。
            // 所属ドキュメントはレベルとは限らない(Prefab エディタの中のネスト Prefab も同じ経路で開く)。
            if (entity.DerivedFrom is not PrefabLink link
                || (EntityDocument.FindOwning(entity) ?? _scene.ActiveDocument) is not { } document)
            {
                return;
            }
            if (_prefabs.PrefabFor(document, link.InstanceId) is not { } prefabId
                || !_registry.TryGetAsset(prefabId, out AssetRecord record))
            {
                return; // 解決できない(消えた Prefab 等)は黙って何もしない。
            }

            // コンテンツブラウザのダブルクリックと同じ経路: 型 ID → CLR 型で振り分けて開く。
            _types.TryGetTypeByWireId(record.TypeId, out Type? assetType);
            try
            {
                await _editors.OpenAssetAsync(new AssetEditorRequest
                {
                    VirtualPath = record.Path,
                    AssetId = prefabId,
                    Extension = Path.GetExtension(record.Path).ToLowerInvariant(),
                    AssetType = assetType,
                });
            }
            catch (Exception e)
            {
                // 「ダブルクリックしたのに何も起きない」を黙らせない。
                _log.Log(LogLevel.Error, $"Prefab を開けませんでした: {record.Path} — {e}", "PrefabEditor");
            }
        }
    }
}
