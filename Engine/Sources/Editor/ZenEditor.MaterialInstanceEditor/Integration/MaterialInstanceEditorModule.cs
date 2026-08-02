using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Extensibility;

namespace ZenEditor.MaterialInstanceEditor.Integration
{
    /// <summary>Material Instance エディタ(窓)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class MaterialInstanceEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, MaterialInstanceEditorContribution>();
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
        private readonly Ipc.RuntimeChannel? _channel;                              // IPC(ヘッドレスでは未登録)
        private readonly ZenEditor.RuntimePreview.AssetPreviewService? _preview;    // プレビュー基盤(未登録=枠は空)
        private readonly UI.Services.IThumbnailService? _thumbnails;
        private readonly ILogService? _log; // 埋め込みが外れた理由の可視化(無言スキップ防止)

        public MaterialInstanceEditorContribution(
            IAssetEditorService editors,
            IAssetManager assets,
            IAssetRegistry registry,
            IContentMount mount,
            IAssetTools tools,
            ICommandRegistry commands,
            IMenuService menus,
            Ipc.RuntimeChannel? channel = null,
            ZenEditor.RuntimePreview.AssetPreviewService? preview = null,
            UI.Services.IThumbnailService? thumbnails = null,
            ILogService? log = null)
        {
            _editors = editors;
            _assets = assets;
            _registry = registry;
            _mount = mount;
            _tools = tools;
            _commands = commands;
            _menus = menus;
            _channel = channel;
            _preview = preview;
            _thumbnails = thumbnails;
            _log = log;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new MaterialInstanceAssetEditorProvider(
                _assets, _registry, _mount, _channel, _preview, _thumbnails, _log));
            CreateMaterialInstanceCommand.Register(_commands, _menus, _tools);
        }
    }
}
