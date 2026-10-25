using System.Collections.Generic;
using System.Reflection;
using Microsoft.Extensions.DependencyInjection;
using ZenEditor.CLI.Handlers;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Operations.Contracts;
using ZenEditor.Operations.Headless;
using ZenEditor.Operations.Hosting;

namespace ZenEditor.CLI
{
    /// <summary>
    /// ヘッドレス CLI の DI 合成(UI 非依存)。エディタ App の <c>ServiceConfig</c> に相当するヘッドレス版:
    /// データ層 + コンテンツドメイン(型登録/cooker)+ project-scoped プラグイン + マウント表を組み、
    /// 拡張貢献(<see cref="IModuleContribution.Contribute"/>)を composition root で一度だけ回す。
    ///
    /// <para>
    /// **ドメインは自己登録**: <c>[Module(ModuleKind.Runtime)]</c> を <see cref="ModuleDiscovery"/> で走査する
    /// (編集者と同じ自己登録・中央リスト無)。CLI の出力に UI モジュール DLL は無いので Runtime だけが載る。
    /// AOT の <c>zen-cook</c>(未実装)は反射走査せず source-gen 側で同 kind を集める想定(コマンドと同じ道)。
    /// </para>
    /// </summary>
    internal static class CliComposition
    {
        public static ServiceProvider Build(
            IReadOnlyList<PathPair> roots, IReadOnlyList<IModule> pluginModules)
        {
            var services = new ServiceCollection();

            // データ層(cook/import と共有する単一の真実)。
            ModuleManager.RegisterAll(services, DataModules.Create());
            // コンテンツドメイン(Material/Texture/Mesh/UiLayout 等)を [Module(Runtime)] 走査で自己登録。
            ModuleManager.RegisterAll(services, ModuleDiscovery.Discover(ModuleKind.Runtime));
            // 有効なプラグインの IModule(解決結果に従って読んだもの。Program → PluginLoading)。
            ModuleManager.RegisterAll(services, pluginModules);

            services.AddSingleton<IContentMount>(new ContentMount(roots));
            // メインスレッド(Operations.md §6f.3)。エディタの UI スレッドの代役で、アセットを書く op(Affinity=Main)はこの 1 本で走る
            // (OperationInvoker が IMainThreadInvoker として引く)。Undo の履歴・AssetManager はこのスレッドの上で使う前提。
            // ファクトリ登録 = コンテナの破棄でスレッドも畳む(インスタンスを直接渡すと DI が Dispose しない)。
            // 継続が投げて誰も受け取らなかった例外は発生時に stderr へ(zen mcp は長寿命で、終了時の検査だけでは届かない)。
            services.AddSingleton<MainThreadInvoker>(_ => new MainThreadInvoker(
                onFault: e => System.Console.Error.WriteLine($"error: unhandled exception on the main thread: {e}")));
            services.AddSingleton<IMainThreadInvoker>(sp => sp.GetRequiredService<MainThreadInvoker>());

            // リフレクションスキーマ(ランタイムの SchemaDump 出力)。Prefab/Level の cook はコンポーネントの型情報で
            // マージするので要る。無ければ登録しない = EntityFactory を要する cooker は「未登録」として扱われる
            // (App と同じファイル・同じローダ。生成コマンドはエラー文に含める)。
            if (System.IO.File.Exists(EditorPaths.ReflectionSchemaFile))
            {
                services.AddSingleton<ZenEditor.Reflection.TypeRegistry>(_ =>
                    ZenEditor.Reflection.Schema.ReflectionSchemaLoader.LoadFromFileWithOverlay(
                        EditorPaths.ReflectionSchemaFile, EditorPaths.ScriptSchemaFile));
                services.AddSingleton<ZenEditor.Reflection.Entities.EntityFactory>();
            }

            // Target=Headless の operation のハンドラ(1 操作 1 本。エディタも同じものを登録する = Operations.md §3.1)。
            // アセットを書く op の入口(AssetEditing)も同じ登録で、このプロセスは IAssetManager の実体を書く(§6f.3)。
            services.AddHeadlessOperationHandlers();
            services.AddSingleton(new OperationHostName(ZenEditor.Operations.OperationHosts.Headless));
            services.AddSingleton<ILevelEditHost, HeadlessLevelEditHost>(); // level.set: ファイルから組んだ文書 → ファイルへ書く
            // プロセスに縛られる op(必ずこのプロセスで実行する。ハンドラもここ)。
            services.AddOperationHandler<RuntimeRunRequest, RuntimeRunResponse, RuntimeRunHandler>(); // エディタ無しの起動→撮影→終了
            services.AddOperationHandler<EditorStartRequest, EditorStartResponse, EditorStartHandler>();
            services.AddOperationHandler<McpConfigRequest, McpConfigResponse, McpConfigHandler>(); // このプロセス(zen)をサーバーにした MCP 設定
            services.AddOperationHandler<VerifyAssetHashesRequest, VerifyAssetHashesResponse, VerifyAssetHashesHandler>();
            // 性能計測(レベルを開く cold/warm の内訳。EditorPerfMeasurement.md §3)。自分を子プロセスで起動する。
            services.AddOperationHandler<BenchLevelOpenRequest, BenchLevelOpenResponse, BenchLevelOpenHandler>();
            // cook の出力が Debug / Profile のネイティブ構成で一致するか(cook キャッシュを構成間で共有する前提の検査)。
            services.AddOperationHandler<BenchCookDeterminismRequest, BenchCookDeterminismResponse, BenchCookDeterminismHandler>();

            var provider = services.BuildServiceProvider();

            // 拡張ポイントへの貢献(型登録等)。エディタ App と同じ contract(root で一度だけ列挙)。
            foreach (IModuleContribution contribution in provider.GetServices<IModuleContribution>())
            {
                contribution.Contribute();
            }

            return provider;
        }
    }
}
