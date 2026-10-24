using System.Collections.Generic;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// データ/サービス層(アセット import・cook・レジストリ等)のモジュール composition。
    /// <b>Avalonia/Python 非依存</b>で、フルエディタとヘッドレス(cook/import CLI・テスト)が
    /// <b>同じ集合</b>から組み立てる単一の真実。UI(Avalonia)依存モジュールはここに入れない。
    ///
    /// 例: ヘッドレスホスト
    /// <code>
    /// var services = new ServiceCollection();
    /// ModuleManager.RegisterAll(services, DataModules.Create());
    /// var provider = services.BuildServiceProvider();
    /// var import = provider.GetRequiredService&lt;IAssetImportService&gt;();
    /// </code>
    /// </summary>
    public static class DataModules
    {
        public static IReadOnlyList<IModule> Create() => new IModule[]
        {
            new ContentModule(),        // アセット/コンテンツ基盤(これ以上割らない)
            new EditorServicesModule(), // log/toast/selection/undo/scene/sync
            new BuiltinAssetTypesModule(), // ビルトイン型の自己登録(将来は各ドメインへ切り出し可)
        };
    }
}
