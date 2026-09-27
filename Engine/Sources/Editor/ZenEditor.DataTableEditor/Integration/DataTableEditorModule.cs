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
using ZenEditor.DataTable;
using ZenEditor.DataTableEditor.ViewModels;
using ZenEditor.DataTableEditor.Views;
using ZenEditor.Reflection;
using ZenEditor.UI;

namespace ZenEditor.DataTableEditor.Integration
{
    /// <summary>Data Table エディタ(タブ)を本体へ組み込むモジュール(DI 構築前)。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class DataTableEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, DataTableEditorContribution>();
            // "New > Data Table" の行構造体ピッカー(ドメインの契約を UI 側が実装。factory が ConfigureAsync で呼ぶ)。
            services.AddSingleton<IDataTableRowStructPicker, RowStructPicker>();
        }
    }

    /// <summary><see cref="IDataTableRowStructPicker"/> のエディタ実装(モーダル)。反射スキーマ(TypeRegistry)は任意。</summary>
    public sealed class RowStructPicker : IDataTableRowStructPicker
    {
        private readonly IServiceProvider _services;

        public RowStructPicker(IServiceProvider services) => _services = services;

        public Task<bool> PickAsync(DataTableCreateOptions options, string targetFolderVirtual) =>
            RowStructPickerDialog.ShowAsync(OwnerWindow, _services.GetService<TypeRegistry>(), options, targetFolderVirtual);

        private static Window? OwnerWindow =>
            (Application.Current?.ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow;
    }

    /// <summary>
    /// 配線(DI 構築後)。アセット型('DTBL' + factory)は <c>ZenEditor.DataTable</c> が登録済みなので、
    /// ここは「開く経路」= <see cref="IAssetEditorProvider"/> の登録だけ。
    /// </summary>
    public sealed class DataTableEditorContribution : IModuleContribution
    {
        private readonly IAssetEditorService _editors;
        private readonly IServiceProvider _services;

        public DataTableEditorContribution(IAssetEditorService editors, IServiceProvider services)
        {
            _editors = editors;
            _services = services;
        }

        public void Contribute()
        {
            _editors.RegisterProvider(new DataTableAssetEditorProvider(_services));
        }
    }

    /// <summary>コンテンツブラウザで Data Table(.znasset)を開いたときの振り分け先。</summary>
    public sealed class DataTableAssetEditorProvider : IAssetEditorProvider
    {
        private readonly IServiceProvider _services;

        public DataTableAssetEditorProvider(IServiceProvider services) => _services = services;

        public Type AssetType => typeof(DataTableAsset);

        public async Task OpenAsync(AssetEditorRequest request)
        {
            // 同一アセットの二重オープンは前面化(タブの dedupeKey = AssetId)。
            if (EditorTabWindow.TryActivateExisting(request.AssetId))
            {
                return;
            }
            var assets = _services.GetRequiredService<IAssetManager>();
            AssetHandle<DataTableAsset> handle = await assets.LoadAssetAsync<DataTableAsset>(request.AssetId);
            if (!assets.TryGet(handle, out DataTableAsset asset))
            {
                return; // id 未解決 / 型不一致
            }
            Open(request.VirtualPath, asset, request.AssetId);
        }

        public EditorTab Open(string virtualPath, DataTableAsset asset, AssetId assetId)
        {
            var vm = new DataTableEditorViewModel(
                _services.GetRequiredService<IAssetManager>(),
                _services.GetService<ILogService>());
            vm.SetAsset(asset, assetId, virtualPath);
            var view = new DataTableEditorView { DataContext = vm };
            EditorTab tab = EditorTabWindow.Open(view, vm, assetId.IsValid ? (object)assetId : null);
            tab.Icon = AssetTypeIcons.ResolveOptional(AssetTypeId.Of(typeof(DataTableAsset)));
            return tab;
        }
    }
}
