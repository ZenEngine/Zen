using System;
using System.IO;
using System.Threading;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;

namespace ZenEditor.Core
{
    /// <summary>ZenEditor.Core が提供するサービスを登録するモジュール。</summary>
    public sealed class CoreModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // アセット型・インポータの中央レジストリ(本体既定を登録。プラグインは後勝ちで上書き可)。
            services.AddSingleton<IAssetTypeRegistry>(_ =>
            {
                var registry = new AssetTypeRegistry();
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(WorldAsset),
                    DisplayName = "World",
                    Factory = new WorldFactory(),
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(Texture2DAsset),
                    DisplayName = "Texture",
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(StaticMeshAsset),
                    DisplayName = "Static Mesh",
                    // cook は Zen-MeshCookHost.dll(C++ MeshCook)へ P/Invoke で委譲。
                    Cooker = new StaticMeshCooker(),
                });
                return registry;
            });
            services.AddSingleton<IAssetImporterRegistry>(_ =>
            {
                var registry = new AssetImporterRegistry();
                registry.RegisterImporter(new TextureImporter());
                registry.RegisterImporter(new FbxMeshImporter());
                return registry;
            });
            services.AddSingleton<ISourceRootRegistry, SourceRootRegistry>();
            // 具象を登録し、AssetId 解決だけの IAssetManager は転送。Load/Serialize は具象のみが知る。
            services.AddSingleton(sp => new AssetManager(
                sp.GetRequiredService<IAssetTypeRegistry>(),
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<IAssetSessionRegistry>()));
            services.AddSingleton<IAssetManager>(sp => sp.GetRequiredService<AssetManager>());
            // 高レベルなアセット操作ファサード(create/duplicate/delete/rename)。低レベルへ委譲のみ。
            services.AddSingleton<IAssetTools, AssetTools>();
            services.AddSingleton<IAssetImportService>(sp => new AssetImportService(
                sp.GetRequiredService<IAssetImporterRegistry>(),
                sp.GetRequiredService<ISourceRootRegistry>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<AssetManager>()));
            // ディレクトリ列挙: Windows は高速 Win32、その他は BCL。
            services.AddSingleton<IDirectoryEnumerator>(_ =>
                OperatingSystem.IsWindows() ? new Win32DirectoryEnumerator() : new ManagedDirectoryEnumerator());
            // 高速・非同期・増分のアセットレジストリ(初回スキャンは Tick→ScanAsync で UI を止めない)。
            services.AddSingleton(sp => new ContentDatabase(
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<IDirectoryEnumerator>(),
                SynchronizationContext.Current));
            // アセットメタ索引(read)。同一 ContentDatabase をコンテンツツリー(read+write)= IContentStore としても公開。
            services.AddSingleton<IAssetRegistry>(sp => sp.GetRequiredService<ContentDatabase>());
            services.AddSingleton<IContentStore>(sp => sp.GetRequiredService<ContentDatabase>());

            // content source 抽象: 実FS + お気に入り(仮想)を集約。コンテンツブラウザはこれを単一の真実にする。
            services.AddSingleton<FavoritesStore>(_ =>
                new FavoritesStore(Path.Combine(EditorPaths.SavedDir, "UserFavorites.json")));
            services.AddSingleton<FileSystemContentSource>(sp =>
                new FileSystemContentSource(
                    sp.GetRequiredService<IContentStore>(),
                    sp.GetRequiredService<IAssetRegistry>(),
                    sp.GetRequiredService<IContentMount>()));
            services.AddSingleton<FavoritesContentSource>(sp =>
                new FavoritesContentSource(sp.GetRequiredService<FavoritesStore>(), sp.GetRequiredService<IContentStore>()));
            services.AddSingleton<ContentSourceRegistry>(sp =>
            {
                var r = new ContentSourceRegistry();
                r.Add(sp.GetRequiredService<FileSystemContentSource>());
                r.Add(sp.GetRequiredService<FavoritesContentSource>());
                return r;
            });
            // TODO: エンジン連携が入ったら EmptyOutlinerDataSource / 実データソースへ差し替える。
            // アウトライナーは現在シーン(ISceneService)駆動。シーンを開くと内容が反映される。
            services.AddSingleton<IOutlinerDataSource, SceneOutlinerDataSource>();
            services.AddSingleton<IUndoService, UndoService>();
            services.AddSingleton<ILogService>(_ => new LogService());
            services.AddSingleton<ISelectionService, SelectionService>();
            // 開いている編集セッションの id 索引。型に依らない保存(コンテンツブラウザ等)の窓口。
            services.AddSingleton<IAssetSessionRegistry, AssetSessionRegistry>();
            services.AddSingleton<ISceneService, SceneService>();

            // シーン同期(Editor ⇄ Runtime)。実 gRPC 受信側が出るまでの既定 transport は in-process ループバック
            // + C# 参照 replica(RuntimeSceneReplica)。外部 runtime に繋ぐときは ISceneSyncBridge を実 bridge へ
            // 差し替えるだけ(InProcessSceneSyncChannel / RuntimeSceneReplica の登録を外す)。
            // OpenScene→Attach の配線は App 側 SceneSyncContribution が行う。
            services.AddSingleton<InProcessSceneSyncChannel>();
            services.AddSingleton<ISceneSyncBridge>(CreateSceneSyncBridge);
            services.AddSingleton<SceneSyncService>(sp =>
                new SceneSyncService(sp.GetRequiredService<ISceneSyncBridge>()));
            services.AddSingleton<RuntimeSceneReplica>(sp =>
                new RuntimeSceneReplica(sp.GetRequiredService<InProcessSceneSyncChannel>().RuntimeEndpoint));
        }

        // 既定は in-process ループバック。環境変数 ZEN_SCENESYNC_TCP="host:port" があれば自前 TCP で
        // 外部 Runtime(C++)へ接続する。接続失敗(Runtime 未起動等)は in-process にフォールバックして
        // エディタ起動を止めない。
        private static ISceneSyncBridge CreateSceneSyncBridge(IServiceProvider sp)
        {
            string? endpoint = Environment.GetEnvironmentVariable("ZEN_SCENESYNC_TCP");
            if (!string.IsNullOrWhiteSpace(endpoint))
            {
                int colon = endpoint.LastIndexOf(':');
                if (colon > 0 && int.TryParse(endpoint[(colon + 1)..], out int port))
                {
                    string host = endpoint[..colon];
                    try
                    {
                        using var cts = new CancellationTokenSource(TimeSpan.FromSeconds(2));
                        return TcpSceneSyncBridge.ConnectAsync(host, port, cts.Token).GetAwaiter().GetResult();
                    }
                    catch
                    {
                        // Runtime 未起動/到達不可 → in-process へフォールバック。
                    }
                }
            }
            return sp.GetRequiredService<InProcessSceneSyncChannel>().EditorEndpoint;
        }
    }
}
