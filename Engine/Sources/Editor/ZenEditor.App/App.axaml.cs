using System;
using System.IO;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Plugins;
using ZenEditor.App.ViewModels;
using ZenEditor.Core.Assets;
using ZenEditor.Extensibility;
using ZenEditor.Ipc;
using ZenEditor.UI;

namespace ZenEditor.App
{
    public partial class App : Application
    {
        private ServiceProvider? _services;
        private RuntimeIpc? _ipc;

        public override void Initialize()
        {
            AvaloniaXamlLoader.Load(this);
        }

        public override void OnFrameworkInitializationCompleted()
        {
            // ドラッグ中のプレビューは 11.3 既定(プレビューボックス)を使う。
            // 四角い枠アドナー(UseFloatingDockAdorner=true)ではなく、こちらの方が分かりやすい。
            Dock.Settings.DockSettings.UseFloatingDockAdorner = false;
            Dock.Settings.DockSettings.EnableWindowMagnetism = true;

            // 1. コンテンツルート登録
            EditorPaths.ConfigureContentRoots();

            // 2. モジュール(.csproj)ごとにサービス登録（水平分割）
            var serviceCollection = new ServiceCollection();
            ServiceConfig.RegisterModules(serviceCollection);

            // 3. プラグイン探索（組込み + Plugins/ フォルダ）→ RegisterServices
            var pluginManager = new PluginManager();
            string pluginsDir = Path.Combine(AppContext.BaseDirectory, "Plugins");
            pluginManager.Discover(new IEditorPlugin[] { new CoreEditorPlugin() }, pluginsDir);
            pluginManager.RegisterAll(serviceCollection);

            // 4. DI 構築 + UI 静的アクセサ設定
            _services = serviceCollection.BuildServiceProvider();
            EditorUI.Services = _services;
            EditorUI.Menus = _services.GetRequiredService<IMenuService>();
            EditorUI.Commands = _services.GetRequiredService<ICommandRegistry>();
            EditorUI.Keymap = _services.GetRequiredService<IKeymap>();
            EditorUI.ContextKeys = _services.GetRequiredService<IContextKeyService>();

            // 5. gRPC サーバ起動（runtime→editor 通知。ベストエフォート）
            _ipc = _services.GetRequiredService<RuntimeIpc>();
            _ = _ipc.StartServerAsync();

            if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            {
                // 6. シェル ViewModel 構築（ドック/ビューポートを含む）
                var mainViewModel = _services.GetRequiredService<MainWindowViewModel>();

                // 7. プラグイン初期化（メニュー等の拡張ポイント登録）
                var host = new EditorHost(_services);
                pluginManager.InitializeAll(host);

                // 8. アセット初回スキャン
                _services.GetRequiredService<IAssetRegistry>().Tick();

                desktop.MainWindow = new MainWindow { DataContext = mainViewModel };
                desktop.Exit += OnExit;
            }

            base.OnFrameworkInitializationCompleted();
        }
        
        private async void OnExit(object? sender, ControlledApplicationLifetimeExitEventArgs e)
        {
            if (_ipc != null)
            {
                await _ipc.DisposeAsync();
            }
            _services?.Dispose();
        }
    }
}
