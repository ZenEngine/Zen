using System;
using System.IO;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.App.ViewModels;
using ZenEditor.App.Viewport;
using ZenEditor.Core;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Sync;
using ZenEditor.UI;
using ZenEditor.AssetTools;
using ZenEditor.Ipc;
using ZenEditor.Reflection;
using ZenEditor.Reflection.Entities;
using ZenEditor.Reflection.Schema;
using ZenEditor.Settings;

namespace ZenEditor.App
{
    /// <summary>ホスト(App)が提供するサービスと拡張基盤を登録するモジュール。</summary>
    [Module(ModuleKind.Editor)]
    public sealed class AppModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // 拡張基盤（ホストが所有）。コマンド/キーマップ/文脈キーは中央の単一データ源。
            services.AddSingleton<ICommandRegistry, CommandRegistry>();
            // command.list / command.invoke(ICommandRegistry は UI 層なのでハンドラは App に置く)。
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.CommandListRequest, ZenEditor.Operations.Contracts.CommandListResponse, Operations.CommandListHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.CommandInvokeRequest, ZenEditor.Operations.Contracts.CommandInvokeResponse, Operations.CommandInvokeHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.ViewportListRequest, ZenEditor.Operations.Contracts.ViewportListResponse, Operations.ViewportListHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.ViewportSplitRequest, ZenEditor.Operations.Contracts.ViewportSplitResponse, Operations.ViewportSplitHandler>(services);
            // runtime.launch(StandaloneLaunchService は App 所有 = ハンドラは App に置く)。
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.RuntimeLaunchRequest, ZenEditor.Operations.Contracts.RuntimeLaunchResponse, Operations.RuntimeLaunchHandler>(services);
            // 地形 op 群(ProceduralLandscape.md §13.12): 書きはエディタが所有(EditorOwnsWrites)= headless 契約のエディタ側実装 + terrain.spline(Editor)。
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainAttributesRequest, ZenEditor.Operations.Contracts.TerrainAttributesResponse, Operations.TerrainAttributesEditorHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainBiomesRequest, ZenEditor.Operations.Contracts.TerrainBiomesResponse, Operations.TerrainBiomesEditorHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainPaintRequest, ZenEditor.Operations.Contracts.TerrainPaintResponse, Operations.TerrainPaintEditorHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainLayersRequest, ZenEditor.Operations.Contracts.TerrainLayersResponse, Operations.TerrainLayersEditorHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainFieldRowsRequest, ZenEditor.Operations.Contracts.TerrainFieldRowsResponse, Operations.TerrainFieldRowsEditorHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainSplineRequest, ZenEditor.Operations.Contracts.TerrainSplineResponse, Operations.TerrainSplineHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.TerrainVolumeRequest, ZenEditor.Operations.Contracts.TerrainVolumeResponse, Operations.TerrainVolumeHandler>(services);
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.FoliageLayerRequest, ZenEditor.Operations.Contracts.FoliageLayerResponse, Operations.FoliageLayerHandler>(services);
            // assets.open(IAssetEditorService は UI 層 = ハンドラは App に置く)。
            ZenEditor.Operations.Hosting.OperationServiceCollectionExtensions
                .AddOperationHandler<ZenEditor.Operations.Contracts.AssetsOpenRequest, ZenEditor.Operations.Contracts.AssetsOpenResponse, Operations.AssetOpenHandler>(services);
            services.AddSingleton<IKeymap, Keymap>();
            services.AddSingleton<IContextKeyService, ContextKeyService>();
            services.AddSingleton<IMenuService, MenuService>();
            // ファイル/フォルダ選択ダイアログ(契約は ZenEditor.Mvvm。独立ツールと同じ実装を共有)。親窓は MainWindow。
            services.AddSingleton<ZenEditor.Mvvm.IFileDialogService>(_ => new StorageProviderFileDialogService());
            services.AddSingleton<IAssetEditorService, AssetEditorService>();
            // アセットのサムネイル(AssetId → JPEG デコード + LRU)。ContentBrowser/マテリアルエディタで共有。
            services.AddSingleton<AssetTools.IThumbnailService, AssetTools.ThumbnailService>();
            // ランタイム描画によるサムネイル生成(StaticMesh/Prefab/Material)。要求口は UI 層の
            // interface、実体は App(Ipc/SceneSync 所有)側。ContentBrowser の自動要求と右クリック
            // コマンドが共有する。
            services.AddSingleton<AssetTools.IThumbnailGenerationService, Services.ThumbnailGenerationService>();

            // リフレクションのスキーマ(Details パネル等で共有する単一インスタンス)。
            // C++ ランタイムが --run=SchemaDump で出力した reflection.schema.json を読み込む。
            // 読めなかった場合、以前はモックへ黙ってフォールバックしていたが、それだと
            // 実スキーマの読み込み失敗に気付けない。将来は IDialogService でユーザーに通知する想定だが、
            // 今は例外を投げて即座に失敗させる。
            services.AddSingleton<TypeRegistry>(sp =>
            {
                // ランタイム exe がスキーマより新しければ(コンポーネント追加/プロパティ変更後のビルド)
                // 起動時に SchemaDump を回して更新する。手動生成の忘れで Add Component 一覧や詳細パネルが
                // 古いままになる事故を防ぐ(失敗しても既存スキーマで続行し、ログに残す)。
                RefreshReflectionSchemaIfStale(sp);
                if (!File.Exists(EditorPaths.ReflectionSchemaFile))
                {
                    throw new InvalidOperationException(
                        $"リフレクションスキーマを読み込めませんでした: {EditorPaths.ReflectionSchemaFile}。" +
                        "ランタイムで生成してください: " +
                        $"Zen-Entry.exe --run=SchemaDump --out=\"{EditorPaths.ReflectionSchemaFile}\"");
                }
                // C# スクリプト型スキーマ(ランタイム起動時に ZenManaged が出力)は任意のオーバーレイ。
                // あればマージされ、スクリプト型が EntityComponent 派生の ZnClass として Add Component
                // 一覧と詳細パネルに出る(無ければ C++ 型のみで起動)。
                return ReflectionSchemaLoader.LoadFromFileWithOverlay(
                    EditorPaths.ReflectionSchemaFile, EditorPaths.ScriptSchemaFile);
            });
            // スキーマからエンティティ/コンポーネントを生成するファクトリ(Entity メニューが使う)。
            services.AddSingleton<EntityFactory>();

            // 詳細パネルのクラス単位 customization(IDetailCustomization)。宣言的に RegisterServices で
            // 入れる(貢献=Contribute だとパネル VM の初回ビルドに間に合わない)。
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.LightComponentDetailsRegistration>();
            // メッシュの slot 名を詳細パネルが同期で引けるようにするキャッシュ(背景ロード + 保存で無効化)。
            services.AddSingleton<Details.MeshMaterialSlotCache>();
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.MeshComponentDetailsRegistration>();
            // 衝突チャネル(Docs/Design/CollisionChannels.md): プリセット/種別/応答表を UE の Collision 節の形で見せる。
            // Collider 派生・キャラクター・地形の 3 系統(同じ 3 プロパティを持つ)。
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.ColliderCollisionDetailsRegistration>();
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.CharacterCollisionDetailsRegistration>();
            services.AddSingleton<DetailPanel.Customization.IDetailCustomizationRegistration,
                Details.TerrainCollisionDetailsRegistration>();
            // アウトライナーは Core の SceneOutlinerDataSource(ISceneService 駆動)を使う。

            // 設定(TOML)。User 層が書き込み先、Engine/Project 層は読み取り専用の下位層(あれば上書き元)。
            services.AddSingleton<IConfigService>(_ =>
                // User(書込み可)= Project/Saved、Engine = 同梱の既定、Project = Project/Config。
                new ConfigService(
                    Path.Combine(EditorPaths.SavedDir, "UserEditor.toml"),
                    new[]
                    {
                        Path.Combine(EditorPaths.EngineDir, "EngineEditor.toml"),
                        Path.Combine(EditorPaths.ConfigDir, "ProjectEditor.toml"),
                    },
                    // プロジェクト単位の設定([SettingsFile(PerProject)])の書き込み先 = Project/Config/<FileName>.toml。
                    EditorPaths.ConfigDir));

            // 起動構成のうちプロジェクト設定(Config/Game.toml)の読み口。SceneSyncService がランタイムへ送る(GameFramework.md §3)。
            services.AddSingleton<Core.Sync.IGameSettingsSource>(sp =>
                new ScriptData.GameSettingsSource(sp.GetRequiredService<IConfigService>()));

            // ホスト固有
            services.AddSingleton<RuntimeChannel>(); // ランタイム⇔エディタの生 TCP チャネル
            services.AddSingleton<RuntimeSceneSyncBridge>();
            services.AddSingleton<ISceneSyncBridge>(sp => sp.GetRequiredService<RuntimeSceneSyncBridge>());
            // アセット参照 Guid → ランタイムが読める絶対パス(SceneSync の RegisterAssetPath 用)。
            // material/texture は cook-on-resolve(descriptor の RuntimeUsesCookedOutput 駆動)で cooked パスを返す。
            services.AddSingleton<ISyncAssetPathResolver>(sp => new AssetPathResolver(
                sp.GetRequiredService<Core.Assets.IAssetRegistry>(),
                sp.GetRequiredService<Core.Assets.IContentMount>(),
                sp.GetRequiredService<Core.Assets.IAssetTypeRegistry>(),
                sp.GetRequiredService<Core.Services.ILogService>()));
            services.AddSingleton<ViewportService>();
            // ランタイム PID の提供(VS デバッガアタッチ等)を具象非依存の seam として公開する。
            services.AddSingleton<Core.Services.IRuntimeProcessProvider>(sp => sp.GetRequiredService<ViewportService>());
            services.AddSingleton<PlayModeService>(); // シェルフ ▶/■ のスクリプト play/edit(接続時の edit 落とし含む)
            services.AddSingleton<StandaloneLaunchService>(); // 起動設定 Standalone Game(cook → 別ウィンドウで起動)
            // ランタイムプレビュー基盤(AssetPreviewService)は ZenEditor.RuntimePreview モジュールが自己登録。
            // App はランタイムプロセスの起動口(IRuntimeHost)だけを提供する(実体 = ViewportService)。
            services.AddSingleton<ZenEditor.RuntimePreview.IRuntimeHost>(
                sp => sp.GetRequiredService<ViewportService>());
            services.AddTransient<MeshPreviewViewModel>(); // 窓ごとに 1 インスタンス(合成ルートが SessionId を設定)
            // アニメプレビュー(SKEL/ANIM): 受信 fan-out は 1 登録(singleton)、VM は窓ごと。
            services.AddSingleton<AnimationPreviewMessages>();
            services.AddTransient<AnimationPreviewViewModel>();
            services.AddSingleton<ViewportViewModel>();
            services.AddSingleton<LogPanelViewModel>();
            services.AddSingleton<HistoryPanelViewModel>();
            services.AddSingleton<Viewport.TerrainToolState>();       // Terrain パネルの表示状態(書き手 = TerrainEditContribution)
            services.AddSingleton<TerrainToolPanelViewModel>();
            services.AddSingleton<ToastHostViewModel>(); // トーストオーバーレイ(IToastService を購読)
            services.AddSingleton<StatusBarViewModel>(); // 下端ステータスバー(IProgressService を購読)
            services.AddSingleton<MainWindowViewModel>();
        }

        /// <summary>
        /// ランタイム exe(Settings の Runtime 指定 or dev レイアウトの同構成)が reflection スキーマより新しければ
        /// <c>Zen-Entry.exe --run=SchemaDump --out=&lt;schema&gt;</c> を同期実行して更新する。exe が見つからない/失敗は
        /// 既存スキーマで続行(初回で無ければ呼び出し側の例外に任せる)。
        /// </summary>
        private static void RefreshReflectionSchemaIfStale(IServiceProvider sp)
        {
            string schema = EditorPaths.ReflectionSchemaFile;
            string runtimeExe;
            try
            {
                Config.RuntimeSettings settings = sp.GetRequiredService<IConfigService>().Load<Config.RuntimeSettings>();
                runtimeExe = RuntimeLocator.ResolveRuntimeExe(settings);
            }
            catch (Exception)
            {
                return; // ランタイム未ビルド等。スキーマの有無は呼び出し側が判定する
            }
            if (File.Exists(schema) && File.GetLastWriteTimeUtc(schema) >= File.GetLastWriteTimeUtc(runtimeExe))
            {
                return;
            }
            try
            {
                string? dir = Path.GetDirectoryName(schema);
                if (!string.IsNullOrEmpty(dir))
                {
                    Directory.CreateDirectory(dir);
                }
                var start = new System.Diagnostics.ProcessStartInfo(runtimeExe)
                {
                    UseShellExecute = false,
                    CreateNoWindow = true,
                    RedirectStandardOutput = true,
                    RedirectStandardError = true,
                    WorkingDirectory = Path.GetDirectoryName(runtimeExe) ?? string.Empty,
                };
                start.ArgumentList.Add("--run=SchemaDump");
                start.ArgumentList.Add($"--out={schema}");
                using System.Diagnostics.Process? process = System.Diagnostics.Process.Start(start);
                if (process == null)
                {
                    return;
                }
                _ = process.StandardOutput.ReadToEndAsync();
                _ = process.StandardError.ReadToEndAsync();
                if (!process.WaitForExit(30_000))
                {
                    try { process.Kill(); } catch (Exception) { }
                }
            }
            catch (Exception)
            {
                // 更新失敗は既存スキーマで続行(詳細パネルに新型が出ないだけ。ログ基盤はこの時点で未構築)。
            }
        }

    }
}
