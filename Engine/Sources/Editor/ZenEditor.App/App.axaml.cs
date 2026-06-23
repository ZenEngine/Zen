using System;
using System.IO;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Input;
using ZenEditor.App.Plugins;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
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

            // 3. 外部プラグイン探索（Plugins/ フォルダの IModule）→ 隔離付き RegisterServices。
            //    本体機能(CoreEditorModule 含む)は上の RegisterModules で登録済み。
            var pluginManager = new PluginManager();
            string pluginsDir = Path.Combine(AppContext.BaseDirectory, "Plugins");
            pluginManager.Discover(pluginsDir);
            pluginManager.RegisterAll(serviceCollection);

            // 4. DI 構築 + UI 静的アクセサ設定
            _services = serviceCollection.BuildServiceProvider();
            EditorUI.Menus = _services.GetRequiredService<IMenuService>();
            EditorUI.Commands = _services.GetRequiredService<ICommandRegistry>();
            EditorUI.Keymap = _services.GetRequiredService<IKeymap>();
            EditorUI.ContextKeys = _services.GetRequiredService<IContextKeyService>();
            // ViewportView は Avalonia 生成で DI されないため、型付きアクセサで唯一のサービスを渡す。
            ViewportService.Current = _services.GetRequiredService<ViewportService>();

            // 5. gRPC サーバ起動（runtime→editor 通知。ベストエフォート）
            _ipc = _services.GetRequiredService<RuntimeIpc>();
            _ = _ipc.StartServerAsync();

            if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            {
                // 6. シェル ViewModel 構築（ドック/ビューポートを含む）
                var mainViewModel = _services.GetRequiredService<MainWindowViewModel>();

                // 7. 拡張ポイントへの貢献を実行。各貢献は ctor 注入で依存を受け取り、ここで配線する。
                //    これが composition root における唯一のサービス列挙（locator はここだけ）。
                foreach (IEditorContribution contribution in _services.GetServices<IEditorContribution>())
                {
                    try { contribution.Contribute(); }
                    catch (Exception ex) { System.Diagnostics.Debug.WriteLine($"[Contribution] {contribution.GetType().Name} failed: {ex.Message}"); }
                }

                // 8. アセット初回スキャン
                _services.GetRequiredService<IAssetRegistry>().Tick();

                // 9. シェル窓 + 入力ルータ。InputManager は composition root で構築して窓へ装着する
                //    （窓に IServiceProvider を持たせない）。Undo の可否変化はメニュー表示へ反映。
                var mainWindow = new MainWindow { DataContext = mainViewModel };
                mainWindow.AttachInput(new InputManager(
                    mainWindow,
                    _services.GetRequiredService<ICommandRegistry>(),
                    _services.GetRequiredService<IKeymap>(),
                    _services.GetRequiredService<IContextKeyService>(),
                    _services.GetRequiredService<ISelectionService>()));
                _services.GetRequiredService<IUndoService>().Changed += mainWindow.RebuildMenu;

                desktop.MainWindow = mainWindow;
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
