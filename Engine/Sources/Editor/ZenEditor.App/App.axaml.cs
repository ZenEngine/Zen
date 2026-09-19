using System;
using System.Collections.Generic;
using System.IO;
using Avalonia;
using Avalonia.Controls.ApplicationLifetimes;
using Avalonia.Markup.Xaml;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.Input;
using ZenEditor.App.Plugins;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Settings;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UndoRedo;
using ZenEditor.UI;
using ZenEditor.Ipc;

namespace ZenEditor.App
{
    public partial class App : Application
    {
        // 引数で .znproj が渡されないときの既定(開発用)。
        private const string DefaultProjectPath = "E:/Zen/Samples/Sandbox/Sandbox.znproj";

        private ServiceProvider? _services;
        private RuntimeChannel? _channel;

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
            // 浮かせたウィンドウをメインの DockControl へ戻すドロップ(別 DockControl 間のドッキング)を許可。
            Dock.Settings.DockSettings.EnableGlobalDocking = true;

            // 1. プロジェクト(.znproj)を引数 or 既定パスから読み、その場所を起点にコンテンツルートを固定。
            //    仮想ルート/コンテンツフォルダは znproj 起点の固定相対(ZenProject の定数)。
            string projectPath = ResolveProjectPath();
            ZenProject.TryLoad(projectPath, out ZenProject project); // 版数 DTO(失敗時は既定値)
            // ディレクトリ・レイアウト(エンジン同梱 + .znproj 相対)は static な EditorPaths(UE FPaths 相当)。
            EditorPaths.ConfigureForProject(AppContext.BaseDirectory, projectPath);

            // 2. モジュール(.csproj)ごとにサービス登録（水平分割）+ マウント表を共有。
            //    仮想⇔実パスのマウント表(IContentMount)は EditorPaths の content root から作る。
            var serviceCollection = new ServiceCollection();
            ServiceConfig.RegisterModules(serviceCollection);
            serviceCollection.AddSingleton(project);
            serviceCollection.AddSingleton<IContentMount>(new ContentMount(EditorPaths.ContentRoots));
            // 中立 IClipboardService の Avalonia 実装。クリップボードは TopLevel 依存なので、アクティブな
            // (メイン)窓の Clipboard を遅延解決する。DI 解決される VM(Details パネル等)へ注入される。
            serviceCollection.AddSingleton<IClipboardService>(_ => new AvaloniaClipboard(
                () => (ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow?.Clipboard));
            // Operations 基盤(zen.exe / MCP からの制御 API)へ Avalonia 固有の UI スレッド実行と終了要求を供給。
            {
                var operationsBridge = new Operations.AvaloniaOperationsBridge();
                serviceCollection.AddSingleton<ZenEditor.Operations.Hosting.IUiThreadInvoker>(operationsBridge);
                serviceCollection.AddSingleton<ZenEditor.Operations.Editor.IEditorLifetime>(operationsBridge);
            }

            // 3. 外部プラグイン探索（Plugins/ フォルダの IModule）→ 隔離付き RegisterServices。
            //    本体機能(AppIntegrationModule + 各機能モジュール)は上の RegisterModules で登録済み。
            var pluginManager = new PluginManager();
            foreach (string pluginsDir in EditorPaths.PluginSearchDirs) // エンジン同梱 + プロジェクト固有
            {
                pluginManager.Discover(pluginsDir);
            }
            pluginManager.RegisterAll(serviceCollection);

            // 4. DI 構築 + UI 静的アクセサ設定
            _services = serviceCollection.BuildServiceProvider();
            EditorUI.Menus = _services.GetRequiredService<IMenuService>();
            EditorUI.Commands = _services.GetRequiredService<ICommandRegistry>();
            EditorUI.Keymap = _services.GetRequiredService<IKeymap>();
            EditorUI.ContextKeys = _services.GetRequiredService<IContextKeyService>();
            {
                // アセットエディタ共通シェルフの Browse(Show in Content Browser)。
                // パスは索引から現在の記録を引き直し、別窓からの依頼なのでメイン窓を前面化する。
                var assetRegistry = _services.GetRequiredService<IAssetRegistry>();
                var navigator = _services.GetRequiredService<ZenEditor.Core.Services.IContentBrowserNavigator>();
                EditorUI.RevealAsset = id =>
                {
                    if (assetRegistry.TryGetAsset(id, out AssetRecord record))
                    {
                        navigator.RevealAsset(record.Path);
                        (ApplicationLifetime as IClassicDesktopStyleApplicationLifetime)?.MainWindow?.Activate();
                    }
                };
                // 同シェルフの Reimport: 型を問わず「封筒の取り込み記録から焼き直せるか/焼き直す」を 1 か所で答える
                // (コンテンツブラウザの右クリック Reimport と同じ経路 = ReimportAssetAsync)。
                var importService = _services.GetRequiredService<IAssetImportService>();
                var thumbnails = _services.GetService<ZenEditor.AssetTools.IThumbnailService>();
                var reimportToasts = _services.GetService<IToastService>();
                var reimportLog = _services.GetRequiredService<ILogService>();
                EditorUI.CanReimportAsset = id =>
                    assetRegistry.TryGetAsset(id, out AssetRecord record) && importService.CanReimport(record.Path);
                EditorUI.ReimportAsset = async id =>
                {
                    if (!assetRegistry.TryGetAsset(id, out AssetRecord record))
                    {
                        return false;
                    }
                    string name = Path.GetFileNameWithoutExtension(record.Path);
                    bool ok;
                    try
                    {
                        ok = await importService.ReimportAssetAsync(record.Path);
                    }
                    catch (Exception ex) when (ex is IOException or InvalidDataException or UnauthorizedAccessException)
                    {
                        reimportLog.Log(LogLevel.Error, $"Reimport failed: {record.Path}: {ex.Message}", category: "LogImport");
                        ok = false;
                    }
                    if (ok)
                    {
                        thumbnails?.Invalidate(id); // 内容が変わったので次回再デコード
                    }
                    reimportToasts?.Show(ok ? $"再インポート完了: {name}" : $"再インポート失敗: {name}(Output Log 参照)",
                        ok ? ToastSeverity.Info : ToastSeverity.Warning);
                    return ok;
                };
            }

            // 5. ランタイム IPC(生 TCP)を開始。接続の成立そのものがハンドシェイク(Hello 便は廃止)。
            _channel = _services.GetRequiredService<RuntimeChannel>();
            ILogService log = _services.GetRequiredService<ILogService>();

            // シリアライズ層の「静かな劣化」警告(未知フィールド破棄・未知コンポーネント skip 等)を
            // Output Log へ流す(Core は出力先非依存の静的 sink)。
            ZenEditor.Core.Serialization.SerializationDiagnostics.Warn =
                message => log.Log(LogLevel.Warning, message, "Serialization");
            _channel.RuntimeConnected += () =>
                log.Log(LogLevel.Info, "Runtime connected (raw TCP).", "LogIpc", "Runtime");
            // ランタイムのログを Output Log へマージする(Source="Runtime"・カテゴリ/重大度はランタイム由来)。
            // 受信は登録制(生成 Reader を On<T> へ直接。ハンドラはソケット読みスレッド — ILogService は
            // スレッドセーフなのでマーシャリング不要)。
            _channel.On<ZenEditor.Generated.Cpp.LogMsgReader>(entry =>
                log.Log(MapRuntimeVerbosity(entry.Level), entry.Message, entry.Category, "Runtime"));
            // ランタイムの通知(GPUキャプチャ完了など)をエディタ内トーストで出す。リンクがあれば
            // クリックで OS 関連付けアプリ(例: .wpix→PIX)で開く。将来スクショ等もこの経路を再利用。
            IToastService toasts = _services.GetRequiredService<IToastService>();
            IShellService? shell = _services.GetService<IShellService>(); // 非 Windows では未登録 → リンクは無効
            _channel.On<ZenEditor.Generated.Cpp.NotificationMsgReader>(n =>
            {
                bool hasLink = !string.IsNullOrEmpty(n.LinkLabel) && !string.IsNullOrEmpty(n.LinkPath);
                string linkPath = n.LinkPath;
                toasts.Show(new Toast
                {
                    Message = n.Message,
                    Severity = Enum.IsDefined((ToastSeverity)n.Severity) ? (ToastSeverity)n.Severity : ToastSeverity.Info,
                    LinkText = hasLink && shell != null ? n.LinkLabel : null,
                    OnLinkClick = hasLink && shell != null ? OpenLink : null,
                });

                void OpenLink() => shell.Open(linkPath);
            });
            // ランタイム応答(ConsoleCommandResult / ViewportCaptureReady)の購読を接続前に張る。
            _ = _services.GetRequiredService<ZenEditor.Operations.Editor.Handlers.RuntimeRequestBridge>();
            _channel.Start();

            // 5b. 制御 API(JSON-RPC)を listen し、発見ファイル(<Project>/Saved/operations.<pid>.json)を出す。
            //     終了時はコンテナの DisposeAsync が host を破棄してファイルを消す。
            //     --allow-eval はここで capability に変換する(クライアントから有効化する手段は無い)。
            {
                var operationsHost = _services.GetRequiredService<ZenEditor.Operations.Editor.EditorOperationsHost>();
                if (Array.Exists(Environment.GetCommandLineArgs(), a => a == "--allow-eval"))
                {
                    operationsHost.EnableCapability("eval");
                }
                operationsHost.Start();
            }

            // 埋め込みランタイム exe を解決する。RuntimeSettings(PerUser)に明示パスがあればそれ、
            // 空ならエディタと同じ構成の dev レイアウト(binaries/win64/<config>/)。見つからなければ例外 →
            // ここ(composition root)で握ってエラーログにする(Viewport は placeholder 表示)。
            // ViewportViewModel は MainWindowViewModel の依存としてこの後に構築されるため、ここで設定を済ませておく。
            {
                ViewportService viewport = _services.GetRequiredService<ViewportService>();
                // ビューポートのツールバー(表示モード等)がランタイムへコンソールコマンドを送るための IPC。
                viewport.Channel = _channel;
                // 配置プレビュー(ドラッグ中ゴースト)対象の Guid → cooked パス登録。
                viewport.RegisterAssetPath = id =>
                    _services.GetRequiredService<ZenEditor.Core.Sync.SceneSyncService>()
                        .EnsureAssetPathRegistered(id);
                try
                {
                    Config.RuntimeSettings runtimeSettings =
                        _services.GetRequiredService<IConfigService>().Load<Config.RuntimeSettings>();
                    viewport.ExePath = Viewport.RuntimeLocator.ResolveRuntimeExe(runtimeSettings);
                    // 起動引数(例: --attachPIX)はユーザー設定(Runtime)から。次回起動から有効。
                    string runtimeArguments = runtimeSettings.RuntimeArguments;
                    // 埋め込みビューポート起動の印。ランタイムは窓を画面外に生成し、SetParent される前に
                    // トップレベルとして一瞬既定位置に現れる「フラッシュ」を防ぐ(発見・埋め込みは可視で成立)。
                    runtimeArguments = $"{runtimeArguments} --embedded";
                    // プロジェクトルートをランタイムへ渡す(ランタイムが SetProjectDirectory → 出力が
                    // {Project}/Saved に揃う。RenderGraph ダンプ/スクショの保存先がエディタと一致)。
                    // (引用しない: ランタイムの CommandLine は引用符を剥がさない。空白入りパスは非対応)
                    if (EditorPaths.HasProject)
                    {
                        runtimeArguments = $"{runtimeArguments} --project={EditorPaths.ProjectDir}";
                    }
                    // C# スクリプトプロジェクト(Scripts/*.csproj)があれば --scripts を自動付与する。
                    // Game.dll 未ビルドでもランタイム側が file watch して初回ビルドを拾う。
                    // (パスは引用しない: ランタイムの CommandLine は引用符を剥がさないため。空白入りパスは非対応)
                    if (EditorPaths.HasProject && System.IO.Directory.Exists(EditorPaths.ProjectScriptsDir)
                        && System.IO.Directory.GetFiles(EditorPaths.ProjectScriptsDir, "*.csproj").Length > 0)
                    {
                        runtimeArguments = $"{runtimeArguments} --scripts={EditorPaths.ProjectGameAssemblyFile}";
                    }
                    viewport.Arguments = runtimeArguments;
                }
                catch (Exception ex)
                {
                    log.Log(LogLevel.Error, ex.Message, "LogRuntime", "Editor");
                }
            }

            if (ApplicationLifetime is IClassicDesktopStyleApplicationLifetime desktop)
            {
                // 6. シェル ViewModel 構築（ドック/ビューポートを含む）
                var mainViewModel = _services.GetRequiredService<MainWindowViewModel>();
                mainViewModel.EnsureUntitledLevel(); // 初回起動 = 名称未設定の空レベル(Save で名前を付けて保存)

                // アセットプレビュー(StaticMesh ダブルクリック)は **メッシュごとに 1 タブ**で
                // EditorTabWindow に開く(同アセット再クリックは前面化)。サービスはシェル(Views)を
                // 知らない=ここで結ぶ。タブタイトル/メニューは VM の変化に追従させる。
                {
                    var assetPreview = _services.GetRequiredService<ZenEditor.RuntimePreview.AssetPreviewService>();
                    // 環境キューブはユーザー設定(Preview Environment)のパスを優先(空 = 既定環境)。
                    assetPreview.EnvironmentCubeProvider = () =>
                        _services.GetRequiredService<IConfigService>().Load<Config.PreviewEnvironmentSettings>().CubeAsset;
                    // wire の assetType でシェルを切り替える。Mesh 系は編集ビューア
                    // (MaterialSlots+Save)、Skeleton/AnimClip は read-only の
                    // アニメーションプレビュー(joint 階層+ボーン表示)。
                    assetPreview.WindowFactory = (sessionId, assetId, assetTypeId) =>
                    {
                        if (assetTypeId == AssetTypeId.Of(typeof(SkeletonAsset))
                            || assetTypeId == AssetTypeId.Of(typeof(AnimClipAsset)))
                        {
                            var animVm = _services.GetRequiredService<ViewModels.AnimationPreviewViewModel>();
                            animVm.SessionId = sessionId;
                            var animView = new Views.AnimationPreviewEditorView { DataContext = animVm };
                            ZenEditor.UI.EditorTab animTab = ZenEditor.UI.EditorTabWindow.Open(
                                animView, animVm, assetId.IsValid ? (object)assetId : null);
                            var animShell = new Views.AnimationPreviewWindowShell(sessionId, animTab, animVm);
                            animVm.ShowAsset(assetId, assetTypeId); // 骨格解決(ANIM は AnimClipAsset.Skeleton)
                            return animShell;
                        }
                        var vm = _services.GetRequiredService<ViewModels.MeshPreviewViewModel>();
                        vm.SessionId = sessionId;
                        var view = new Views.MeshPreviewEditorView { DataContext = vm };
                        // タブ化契約(IEditorTabDocument)経由で開く。タイトル/メニュー追従・
                        // クローズ時の Detach は汎用側が配線する。
                        // dedupeKey = アセット id(集中ガード/直接経路の両方で「1 アセット = 1 タブ」)。
                        ZenEditor.UI.EditorTab tab = ZenEditor.UI.EditorTabWindow.Open(
                            view, vm, assetId.IsValid ? (object)assetId : null);
                        var shell = new Views.MeshPreviewWindowShell(sessionId, tab, vm);
                        vm.ShowAsset(assetId); // 詳細パネル(MaterialSlots)を読み込む
                        return shell;
                    };
                }

                // 7. 拡張ポイントへの貢献を実行。各貢献は ctor 注入で依存を受け取り、ここで配線する。
                //    これが composition root における唯一のサービス列挙（locator はここだけ）。
                foreach (IModuleContribution contribution in _services.GetServices<IModuleContribution>())
                {
                    try { contribution.Contribute(); }
                    catch (Exception ex) { System.Diagnostics.Debug.WriteLine($"[Contribution] {contribution.GetType().Name} failed: {ex.Message}"); }
                }

                // 8. アセット初回スキャン
                _services.GetRequiredService<IContentStore>().Tick();

                // 9. シェル窓 + 入力ルータ。InputManager は composition root で構築して窓へ装着する
                //    （窓に IServiceProvider を持たせない）。Undo の可否変化はメニュー表示へ反映。
                var mainWindow = new MainWindow { DataContext = mainViewModel };
                mainWindow.AttachInput(new InputManager(
                    mainWindow,
                    _services.GetRequiredService<ICommandRegistry>(),
                    _services.GetRequiredService<IKeymap>(),
                    _services.GetRequiredService<IContextKeyService>(),
                    _services.GetRequiredService<ISelectionService>(),
                    _services.GetRequiredService<IClipboardService>()));
                _services.GetRequiredService<IUndoRedo>().Changed += mainWindow.RebuildMenu;

                desktop.MainWindow = mainWindow;
                // メインウィンドウ 1 枚のアプリ: メインを閉じたら常に終了する(既定の OnLastWindowClose だと
                // アセットプレビュー窓が開いている間はメインを閉じてもプロセスが残り、埋め込みランタイム
                // (kill-on-close Job)も道連れに落ちない=exe が終了しないバグになる)。終了時に残る
                // プレビュー窓は Avalonia が自動で閉じる。
                desktop.ShutdownMode = Avalonia.Controls.ShutdownMode.OnMainWindowClose;
                desktop.Exit += OnExit;
            }

            base.OnFrameworkInitializationCompleted();
        }

        // ランタイムのログレベル。C++ zen::LogLevel と C# LogLevel は値が一致しているので素直にキャストする
        // (範囲外は Info にフォールバック)。
        private static LogLevel MapRuntimeVerbosity(byte level) =>
            level <= (byte)LogLevel.Fatal ? (LogLevel)level : LogLevel.Info;

        // 起動引数からプロジェクトパスを解決(CLI と同じ ZenProject.TakeProjectPath を使う)。
        // 受理形式: --project <path> / --project=<path> / 裸の *.znproj。無ければ開発用の既定。
        private static string ResolveProjectPath()
        {
            string[] raw = Environment.GetCommandLineArgs();
            var argv = new List<string>(raw.Length);
            for (int i = 1; i < raw.Length; i++) // [0] は exe 自身なので除く
            {
                argv.Add(raw[i]);
            }
            return ProjectArgs.TakeProjectPath(argv) ?? DefaultProjectPath;
        }

        private async void OnExit(object? sender, ControlledApplicationLifetimeExitEventArgs e)
        {
            // RuntimeChannel など IAsyncDisposable のみのサービスがあるため、コンテナは DisposeAsync で破棄する
            // (同期 Dispose は InvalidOperationException になる)。所有サービス(_channel 含む)も併せて破棄される。
            if (_services is not null)
            {
                await _services.DisposeAsync();
            }
        }
    }
}
