using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.DetailPanel;
using ZenEditor.UI;
using ZenEditor.AssetTools;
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
            // タブのメニューバー(File: 保存/閉じる)。VM が Build して EditorTab.MenuItems へ載せる。
            services.AddSingleton<IModuleContribution, PrefabEditorMenuContribution>();
            // 詳細パネルの「元の値」= テンプレート値(上書きの可視化 + Revert to Prefab)。
            services.AddSingleton<IModuleContribution, PrefabBaselineContribution>();
            // アウトライナーの Prefab インスタンス行ダブルクリック → Prefab エディタ(Outliner は Prefab を知らない)。
            services.AddSingleton<IModuleContribution, PrefabInstanceOpenContribution>();
            // アウトライナー → コンテンツブラウザへドロップして Prefab 化(ContentBrowser は Entity を知らない)。
            services.AddSingleton<ZenEditor.ContentBrowser.IContentDropHandler, EntityToPrefabDropHandler>();
            // 逆方向: コンテンツブラウザの Prefab をアウトライナー/ビューポートへドロップしてインスタンス化。
            services.AddSingleton<ZenEditor.Core.Services.ISceneAssetSpawner, PrefabSceneSpawner>();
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
        private readonly IPropertyEditorRegistry _propertyEditors;
        private readonly ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry _customizations;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly Core.Services.ISceneService _scene;
        private readonly Prefab.PrefabLevelExtension _prefabs;
        private readonly Prefab.PrefabInstanceService _instances; // 確定時のインスタンスへのライブ反映
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview; // プレビュー基盤(未登録=枠は空)
        private readonly Core.Services.ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)
        private readonly ZenEditor.RuntimePreview.IPreviewCommands? _previewCommands; // ビューポートツールバー(ViewMode)の送信先
        private readonly System.Collections.Generic.IEnumerable<IEntityDocumentExtension> _extensions; // ドキュメント拡張(レベルと同じ組)
        private readonly Core.Services.IEntityActivationService? _activation; // ネスト Prefab のダブルクリック

        public PrefabEditorContribution(
            IAssetEditorService editors,
            IAssetManager assets,
            EntityFactory entities,
            IPropertyEditorRegistry propertyEditors,
            ZenEditor.DetailPanel.Customization.IDetailCustomizationRegistry customizations,
            ICommandRegistry commands,
            IMenuService menus,
            Core.Services.ISceneService scene,
            Prefab.PrefabLevelExtension prefabs,
            Prefab.PrefabInstanceService instances,
            System.Collections.Generic.IEnumerable<IEntityDocumentExtension> extensions,
            Core.Services.IEntityActivationService? activation = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            Core.Services.ILogService? log = null,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null)
        {
            _preview = preview;
            _log = log;
            _previewCommands = previewCommands;
            _editors = editors;
            _assets = assets;
            _entities = entities;
            _commands = commands;
            _menus = menus;
            _scene = scene;
            _prefabs = prefabs;
            _instances = instances;
            _extensions = extensions;
            _activation = activation;
            // 詳細パネルの編集子レジストリ(アセット参照ピッカー込み = mesh/material 参照を Guid 生文字列で
            // 出さない)と customization レジストリ。DetailPanelModule 登録の DI singleton を注入で受け取る
            // (必須)— ここで new するとサービス欠け(Show in Content Browser が静かに消える等)の温床になる。
            _propertyEditors = propertyEditors;
            _customizations = customizations;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new PrefabAssetEditorProvider(_assets, _entities, _propertyEditors, _preview,
                clipboard: null, log: _log, previewCommands: _previewCommands, customizations: _customizations, instances: _instances,
                extensions: _extensions, prefabs: _prefabs, activation: _activation));
            PlaceInLevelCommand.Register(_commands, _menus, _scene, _prefabs);
        }
    }
}
