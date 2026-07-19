using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel;
using ZenEditor.Extensibility;
using ZenEditor.Reflection.Entities;

namespace ZenEditor.PrefabEditor.Integration
{
    /// <summary>Prefab エディタ(窓)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class PrefabEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, PrefabEditorContribution>();
            // 詳細パネルの「元の値」= テンプレート値(上書きの可視化 + Revert to Prefab)。
            services.AddSingleton<IModuleContribution, PrefabBaselineContribution>();
            // アウトライナー → コンテンツブラウザへドロップして Prefab 化(ContentBrowser は Entity を知らない)。
            services.AddSingleton<ZenEditor.ContentBrowser.IContentDropHandler, EntityToPrefabDropHandler>();
        }
    }

    /// <summary>
    /// Prefab エディタの配線(DI 構築後)。アセット型は <c>ZenEditor.Prefab</c> 側が登録済みなので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけ。
    /// </summary>
    public sealed class PrefabEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IAssetManager _assets;
        private readonly EntityFactory _entities;
        private readonly AssetReferencePropertyEditor _assetEditor;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly Core.Services.ISceneService _scene;
        private readonly Prefab.PrefabLevelExtension _prefabs;

        public PrefabEditorContribution(
            IAssetEditorService editors,
            IAssetManager assets,
            EntityFactory entities,
            IAssetRegistry assetRegistry,
            IAssetTypeRegistry assetTypes,
            ICommandRegistry commands,
            IMenuService menus,
            Core.Services.ISceneService scene,
            Prefab.PrefabLevelExtension prefabs)
        {
            _editors = editors;
            _assets = assets;
            _entities = entities;
            _commands = commands;
            _menus = menus;
            _scene = scene;
            _prefabs = prefabs;
            // アセット参照ピッカー(mesh/material 参照を Guid 生文字列で出さない)。
            _assetEditor = new AssetReferencePropertyEditor(assetRegistry, assetTypes);
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new PrefabAssetEditorProvider(_assets, _entities, _assetEditor));
            PlaceInLevelCommand.Register(_commands, _menus, _scene, _prefabs);
        }
    }
}
