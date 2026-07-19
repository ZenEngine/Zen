using System;
using System.IO;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;
using ZenEditor.Core.Sync;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core
{
    /// <summary>ZenEditor.Core が提供するサービスを登録するモジュール。</summary>
    public sealed class CoreModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // PropertyGrid で AssetId / AssetId<T> を Guid 文字列 + アセットピッカーとして扱う型アダプタ。
            // 基盤(Reflection)は具体型を知らず、Core がここで登録する(依存は下向きのみ)。
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());

            // アセット型・インポータの中央レジストリ(本体既定を登録。プラグインは後勝ちで上書き可)。
            services.AddSingleton<IAssetTypeRegistry>(_ =>
            {
                var registry = new AssetTypeRegistry();
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(LevelAsset),
                    DisplayName = "Level",
                    Factory = new LevelFactory(),
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(Texture2DAsset),
                    DisplayName = "Texture",
                    // cook は Zen-TextureCooker.exe(C++ texcook)へ委譲。Compression を読んで --compression で渡す。
                    Cooker = new TextureCooker(registry),
                    // ランタイム(ResTexture)はソース(TextureSource payload)を読めない → cook 出力を登録する。
                    RuntimeUsesCookedOutput = true,
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(StaticMeshAsset),
                    DisplayName = "Static Mesh",
                    // cook は Zen-MeshCookHost.dll(C++ MeshCook)へ P/Invoke で委譲。
                    Cooker = new StaticMeshCooker(),
                    // ランタイムへは cook 出力を届ける(cook 段で焼く最適化をランタイムが読む前提。
                    // ReadMeshAssetFile はソースも読めるが、エディタ経路の正は cooked)。
                    RuntimeUsesCookedOutput = true,
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(SkinnedMeshAsset),
                    DisplayName = "Skinned Mesh",
                    // cook = メッシュレット/LOD 生成(Zen-MeshCookHost.dll の ZenCookSkinnedMesh)。
                    Cooker = new SkinnedMeshCooker(),
                    RuntimeUsesCookedOutput = true,
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(SkeletonAsset),
                    DisplayName = "Skeleton",
                    // cook 不要: Fbx2Asset の出力(product blob)がそのままランタイム形式。
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(AnimClipAsset),
                    DisplayName = "Anim Clip",
                    // cook 不要: 同上(固定レートベイク済み。圧縮を入れる段で cooker を足す)。
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = typeof(UiLayoutAsset),
                    DisplayName = "UI Layout",
                    Factory = new UiLayoutFactory(),
                    // cook = オーサリング JSON → タグ付きバイナリ(Zen-UiLayoutCookHost.dll へ P/Invoke)。
                    Cooker = new UiLayoutCooker(registry),
                    // ランタイム(ResUiLayout)は JSON を読まない。cook 出力(パース不要)を登録する。
                    RuntimeUsesCookedOutput = true,
                });
                return registry;
            });
            services.AddSingleton<IAssetImporterRegistry>(_ =>
            {
                var registry = new AssetImporterRegistry();
                registry.RegisterImporter(new TextureImporter());
                registry.RegisterImporter(new FbxMeshImporter());
                registry.RegisterImporter(new UiLayoutImporter());
                return registry;
            });
            services.AddSingleton<ISourceRootRegistry, SourceRootRegistry>();
            // Asset ⇄ .znasset のシリアライザ。ロード/保存(AssetManager)のほか、create/duplicate
            // (AssetTools)・import(AssetImportService)・CLI resave が直接使う(キャッシュ不関与の変換)。
            services.AddSingleton(sp => new AssetSerializer(sp.GetRequiredService<IAssetTypeRegistry>()));
            services.AddSingleton<IAssetManager>(sp => new AssetManager(
                sp.GetRequiredService<AssetSerializer>(),
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<IAssetSessionRegistry>()));
            // 高レベルなアセット操作ファサード(create/duplicate/delete/rename)。低レベルへ委譲のみ。
            services.AddSingleton<IAssetTools, AssetTools>();
            // Asset Index(AssetSystemV2 §8: Type/GUID/Name/Links のみ・payload は索引更新時だけ開く)。
            services.AddSingleton(sp => new AssetIndexService(
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<IAssetManager>()));
            // 参照グラフ(リファレンスビューア)= 索引の読み口(全 payload 走査はしない)。
            services.AddSingleton(sp => new AssetReferenceService(
                sp.GetRequiredService<AssetIndexService>()));
            services.AddSingleton<IAssetImportService>(sp => new AssetImportService(
                sp.GetRequiredService<IAssetImporterRegistry>(),
                sp.GetRequiredService<ISourceRootRegistry>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<AssetSerializer>(),
                sp.GetRequiredService<IAssetManager>()));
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
                new FavoritesContentSource(
                    sp.GetRequiredService<FavoritesStore>(),
                    sp.GetRequiredService<IContentStore>(),
                    sp.GetRequiredService<IAssetRegistry>()));
            services.AddSingleton<ContentSourceRegistry>(sp =>
            {
                var r = new ContentSourceRegistry();
                r.Add(sp.GetRequiredService<FileSystemContentSource>());
                r.Add(sp.GetRequiredService<FavoritesContentSource>());
                return r;
            });
            // アウトライナーは現在シーン(ISceneService)駆動。シーンを開くと内容が反映される。
            services.AddSingleton<IOutlinerDataSource, SceneOutlinerDataSource>();
            services.AddSingleton<IUndoService, UndoService>();
            services.AddSingleton<ILogService>(_ => new LogService());
            services.AddSingleton<IToastService, ToastService>();
            services.AddSingleton<ISelectionService, SelectionService>();
            // 開いている編集セッションの id 索引。型に依らない保存(コンテンツブラウザ等)の窓口。
            services.AddSingleton<IAssetSessionRegistry, AssetSessionRegistry>();
            services.AddSingleton<ISceneService, SceneService>();

            // Core owns the sync model/service. ZenEditor.App replaces this with RuntimeSceneSyncBridge.
            // schema(TypeRegistry)/asset path resolver は上位(App)が登録すれば使われる(無ければコンポーネント
            // 随伴送信を行わない=エンティティ骨格のみの同期にフォールバック)。
            services.AddSingleton<ISceneSyncBridge>(_ => new NoopSceneSyncBridge());
            services.AddSingleton<SceneSyncService>(sp =>
                new SceneSyncService(
                    sp.GetRequiredService<ISceneSyncBridge>(),
                    sp.GetService<Reflection.TypeRegistry>(),
                    sp.GetService<ISyncAssetPathResolver>(),
                    // UI の SynchronizationContext を渡すと cook-on-resolve がバックグラウンド化される
                    // (レベルオープン時に material/texture の cook で UI が固まらない)。
                    SynchronizationContext.Current));
        }

        private sealed class NoopSceneSyncBridge : ISceneSyncBridge
        {
            public event Action<SceneSyncMessage>? Received
            {
                add { }
                remove { }
            }

            public void Send(SceneSyncMessage message)
            {
            }
        }
    }
}
