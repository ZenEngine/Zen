using System;
using System.IO;
using System.Threading;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.Reflection.Config;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// アセット/コンテンツ基盤(bevy_asset / Stride.Core.Assets 相当)。**これ以上は割らない**:
    /// 型/importer レジストリ・Serializer・Manager・Tools・Index・Import 基盤・ContentDatabase・Mount・Sources。
    /// ビルトインのアセット**型**は <see cref="BuiltinAssetTypesModule"/> が自己登録し、汎用エディタサービスは
    /// <see cref="EditorServicesModule"/> が持つ(この 3 つで旧 CoreModule を構成)。UI/Avalonia 非依存。
    /// </summary>
    public sealed class ContentModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // PropertyGrid で AssetId / AssetId<T> を Guid 文字列 + アセットピッカーとして扱う型アダプタ。
            // 基盤(Reflection)は具体型を知らず、Core がここで登録する(依存は下向きのみ)。
            ConfigReflector.RegisterAdapter(new AssetIdTypeAdapter());

            // アセット型・インポータの中央レジストリ(**空**で公開)。ビルトイン型は BuiltinAssetTypesModule が、
            // 追加ドメイン(Material 等)は各ドメインモジュールが RegisterType で自己登録する(登録の反転)。
            services.AddSingleton<IAssetTypeRegistry>(_ => new AssetTypeRegistry());
            services.AddSingleton<IAssetImporterRegistry>(_ => new AssetImporterRegistry());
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
            // 削除ガード(被参照が残るアセットの削除前チェック)。UI 非依存の判定のみ(ダイアログは呼び出し側)。
            services.AddSingleton(sp => new AssetDeleteGuard(
                sp.GetRequiredService<AssetReferenceService>()));
            // 参照の付け替え(削除ダイアログの「参照を置換」)。payload/ImportMap のバイト書き換え + 上書き。
            services.AddSingleton(sp => new AssetReferenceReplacer(
                sp.GetRequiredService<IAssetRegistry>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<IAssetManager>(),
                sp.GetRequiredService<AssetSerializer>()));
            // FBX 由来の Skeleton/AnimClip/SkinnedMesh 関係の editor-only 索引(AnimClip の既定 Skeleton 解決)。
            services.AddSingleton<IImportGroupIndex>(_ =>
                new ImportGroupIndex(Path.Combine(EditorPaths.SavedDir, "ImportGroups.json")));
            // インポート台帳(ソース → 取り込み先・設定・内容スタンプ)。エディタ/CLI 共有。再インポートの根拠と
            // ソース外部更新(SVN 等)検知の両方に使う。
            services.AddSingleton<IImportLedger>(_ =>
                new ImportLedger(Path.Combine(EditorPaths.SavedDir, "ImportLedger.json")));
            services.AddSingleton<IAssetImportService>(sp => new AssetImportService(
                sp.GetRequiredService<IAssetImporterRegistry>(),
                sp.GetRequiredService<ISourceRootRegistry>(),
                sp.GetRequiredService<IContentStore>(),
                sp.GetRequiredService<IContentMount>(),
                sp.GetRequiredService<AssetSerializer>(),
                sp.GetRequiredService<IAssetManager>(),
                sp.GetService<ISceneMeshComposer>(), // Mesh モジュールが提供(ヘッドレス構成では null 可)
                sp.GetRequiredService<IImportGroupIndex>(),
                // シーン合成(App が提供。Material グラフ依存)。pipeline がこのサービスを注入するため
                // 遅延解決(呼び出し時に引く)で循環を断つ。ヘッドレス構成では null。
                () => sp.GetService<ISceneAssetPipeline>(),
                sp.GetRequiredService<IImportLedger>()));
            // ディレクトリ列挙の既定は BCL。プラットフォーム固有の高速版(Win32)は ZenEditor.Platform.Windows の
            // モジュールが後から上書き登録する(Core はプラットフォームアセンブリに依存しない)。
            services.AddSingleton<IDirectoryEnumerator>(_ => new ManagedDirectoryEnumerator());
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
        }
    }
}
