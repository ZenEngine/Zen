using System;
using System.Collections.Generic;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Tests
{
    /// <summary>
    /// 独立ヘッドレス exe(cook/import CLI)が <b>UI(Avalonia)無し</b>で
    /// データ層 DI を組み、import/cook サービスを解決できることを保証する。
    /// </summary>
    public class HeadlessCompositionTests
    {
        [Fact]
        public void DataModules_ComposeAssetServices_WithoutUi()
        {
            var services = new ServiceCollection();
            ModuleManager.RegisterAll(services, DataModules.Create());
            // レイアウト(EditorPaths)は static。マウント表はホスト(App/CLI)が起動時に与える単一の真実。
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            using ServiceProvider provider = services.BuildServiceProvider();

            // import/cook CLI が必要とする中核サービスが UI 抜きで解決できる。
            Assert.NotNull(provider.GetRequiredService<IAssetImportService>());
            Assert.NotNull(provider.GetRequiredService<IAssetTools>()); // create/duplicate/delete/rename(CLI からも)
            Assert.NotNull(provider.GetRequiredService<IAssetManager>());
            Assert.NotNull(provider.GetRequiredService<IAssetTypeRegistry>());
            Assert.NotNull(provider.GetRequiredService<IAssetImporterRegistry>());
        }
    }
}
