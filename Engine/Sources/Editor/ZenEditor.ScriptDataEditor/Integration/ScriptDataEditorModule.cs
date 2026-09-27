using System;
using System.Threading.Tasks;
using Avalonia;
using Avalonia.Controls;
using Avalonia.Controls.ApplicationLifetimes;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.AssetTools;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.DetailPanel;
using ZenEditor.Reflection;
using ZenEditor.ScriptData;
using ZenEditor.ScriptDataEditor.ViewModels;
using ZenEditor.ScriptDataEditor.Views;
using ZenEditor.UI;

namespace ZenEditor.ScriptDataEditor.Integration
{
    /// <summary>ScriptData エディタ(タブ)と作成時の型の選択画面を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class ScriptDataEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, ScriptDataEditorContribution>();
            services.AddSingleton<IModuleContribution, LevelSettingsContribution>();
            // "New > Script Data" の型の選択画面(ドメインの契約を UI 側が実装。factory が ConfigureAsync で呼ぶ)。
            services.AddSingleton<IScriptDataTypePicker, ScriptDataTypePicker>();
            // assets.set のエディタ側(書き込みの所有者 = エディタ。AgentOperations.md §8.4)。
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.AssetsSetRequest, ZenEditor.Operations.Contracts.AssetsSetResponse, ScriptDataAssetsSetHandler>(services);
        }
    }

    /// <summary><see cref="IScriptDataTypePicker"/> のエディタ実装(モーダル)。候補は型レジストリ(スクリプト型 schema)から引く。</summary>
    public sealed class ScriptDataTypePicker : IScriptDataTypePicker
    {
        private readonly IServiceProvider _services;

        public ScriptDataTypePicker(IServiceProvider services) => _services = services;

        public Task<bool> PickAsync(ScriptDataCreateOptions options, string targetFolderVirtual) =>
            ScriptDataTypePickerDialog.ShowAsync(OwnerWindow, _services.GetService<TypeRegistry>(), options, targetFolderVirtual);

        private static Window? OwnerWindow =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
    }

    /// <summary>
    /// 配線(DI 構築後)。アセット型(Zen.ScriptData + factory + cooker)は ZenEditor.ScriptData が登録済みなので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけ。
    /// </summary>
    public sealed class ScriptDataEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public ScriptDataEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute() => _editors.RegisterProvider(new ScriptDataAssetEditorProvider(_services));
    }

    /// <summary>
    /// Window &gt; Level Settings。開いているレベルの設定(既定の Experience。Docs/Design/GameFramework.md §3)のタブを開く
    /// (既に開いていれば前面化。レベルの切り替えにはタブが追従する)。
    /// </summary>
    public sealed class LevelSettingsContribution : IModuleContribution
    {
        public const string CommandId = "Window.LevelSettings";

        /// <summary>タブの二重オープン防止キー(レベルに依らず 1 つ)。</summary>
        public static readonly object DedupeKey = new();

        private readonly ICommandRegistry _commands;
        private readonly IMenuService _menus;
        private readonly IServiceProvider _services;

        public LevelSettingsContribution(ICommandRegistry commands, IMenuService menus, IServiceProvider services)
        {
            _commands = commands;
            _menus = menus;
            _services = services;
        }

        public void Contribute()
        {
            _commands.Register(new CommandDescriptor
            {
                Id = CommandId,
                Title = "Level Settings",
                Category = "Window",
                ExternallyInvocable = true, // 自動化(zen command invoke)から開けるようにする
                Execute = _ => Open(),
            });
            // Window メニューの本体(サブメニュー宣言)は CoreShellContribution。ここは項目を足すだけ。
            _menus.Menu("MainMenu/Window").Section("Tools").Add(CommandId);
        }

        private void Open()
        {
            if (EditorTabWindow.TryActivateExisting(DedupeKey))
            {
                return;
            }
            var vm = new LevelSettingsViewModel(
                _services.GetRequiredService<ISceneService>(),
                _services.GetRequiredService<LevelSettingsExtension>(),
                _services.GetRequiredService<IPropertyEditorRegistry>(),
                _services.GetService<IClipboardService>());
            EditorTabWindow.Open(new LevelSettingsView { DataContext = vm }, vm, DedupeKey);
        }
    }

    /// <summary>コンテンツブラウザで ScriptData(.znasset)を開いたときの振り分け先。</summary>
    public sealed class ScriptDataAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public ScriptDataAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(ScriptDataAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<ScriptDataAsset> handle = await assets.LoadAssetAsync<ScriptDataAsset>(request.AssetId);
            if (!assets.TryGet(handle, out ScriptDataAsset asset))
            {
                return;
            }
            Open(request.VirtualPath, asset, request.AssetId);
        }

        public EditorTab Open(string virtualPath, ScriptDataAsset asset, AssetId assetId)
        {
            var vm = new ScriptDataEditorViewModel(
                _services.GetRequiredService<IAssetManager>(),
                _services.GetRequiredService<TypeRegistry>(),
                _services.GetService<IPropertyEditorRegistry>(),
                _services.GetService<IClipboardService>(),
                _services.GetService<ILogService>());
            vm.SetAsset(asset, assetId, virtualPath);
            var view = new ScriptDataEditorView { DataContext = vm };
            return EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
        }
    }
}
