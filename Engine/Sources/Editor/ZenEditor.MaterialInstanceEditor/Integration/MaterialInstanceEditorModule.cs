using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.DetailPanel;
using ZenEditor.DetailPanel.Customization;
using ZenEditor.MaterialInstanceEditor.ViewModels;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>Material Instance エディタ(窓)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class MaterialInstanceEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, MaterialInstanceEditorContribution>();
            // 親/テクスチャのアセットピッカー(述語フィルタ付き)。DetailPanel の共有 registry には入れず、
            // クラス Id(MaterialInstanceRows.ClassId)限定の customization として宣言する。
            services.AddSingleton<IDetailCustomizationRegistration>(sp => new MaterialInstanceDetailsRegistration(
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetService<IAssetTypeRegistry>(),
                sp.GetService<IThumbnailService>()));
        }
    }

    /// <summary>
    /// Material Instance エディタの配線(DI 構築後)。アセット型(MATI + factory/cooker)は
    /// <c>ZenEditor.Material</c> 側が登録済みなので、ここは「開く経路」= <see cref="IAssetEditorProvider"/> と
    /// 右クリック「Create Material Instance」の登録だけ。
    /// </summary>
    public sealed class MaterialInstanceEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IAssetManager _assets;
        private readonly IAssetRegistry _registry;
        private readonly IContentMount _mount;
        private readonly IAssetTools _tools;
        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly ZenEditor.RuntimePreview.IPreviewCommands? _previewCommands; // viewport 操作(ヘッドレスでは未登録)
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview;    // プレビュー基盤(未登録=枠は空)
        private readonly IPropertyEditorRegistry _propertyEditors; // DetailPanelModule の DI singleton(必須)
        private readonly IDetailCustomizationRegistry _customizations;
        private readonly ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)
        private readonly IContentBrowserNavigator? _navigator; // 「親を検索」の飛び先(ヘッドレスでは未登録)

        public MaterialInstanceEditorContribution(
            IAssetEditorService editors,
            IAssetManager assets,
            IAssetRegistry registry,
            IContentMount mount,
            IAssetTools tools,
            ICommandRegistry commands,
            IMenuService menus,
            IPropertyEditorRegistry propertyEditors,
            IDetailCustomizationRegistry customizations,
            ZenEditor.RuntimePreview.IPreviewCommands? previewCommands = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            ILogService? log = null,
            IContentBrowserNavigator? navigator = null)
        {
            _navigator = navigator;
            _propertyEditors = propertyEditors;
            _customizations = customizations;
            _editors = editors;
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _tools = tools;
            _commands = commands;
            _menus = menus;
            _previewCommands = previewCommands;
            _preview = preview;
            _log = log;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialInstanceAssetEditorProvider(
                _assets, _registry, _mount, _propertyEditors, _previewCommands, _preview, _log, _customizations));
            CreateMaterialInstanceCommand.Register(_commands, _menus, _tools);
            if (_navigator != null)
            {
                var parentResolver = new MaterialInstanceParentResolver(_assets, _registry, _mount);
                RevealMaterialInstanceParentCommand.Register(_commands, _menus, _registry, _navigator, parentResolver.Resolve);
            }
        }
    }
}
