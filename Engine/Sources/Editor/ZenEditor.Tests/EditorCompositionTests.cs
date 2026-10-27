using System;
using System.Collections.Generic;
using System.Threading;
using System.Threading.Tasks;
using Microsoft.Extensions.DependencyInjection;
using Xunit;
using ZenEditor.App;
using ZenEditor.App.ViewModels;
using ZenEditor.ContentBrowser.ViewModels;
using ZenEditor.Core;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Services;
using ZenEditor.UI;
using ZenEditor.SceneOutliner.ViewModels;
using ZenEditor.UI.Panes;

namespace ZenEditor.Tests
{
    /// <summary>
    /// フルエディタの DI 合成(App.axaml.cs と同じ登録手順)が <b>組み立て時検証</b>(ValidateOnBuild)を通ること。
    /// 生成はせず「全登録のコンストラクタ依存が解決可能か」だけを見る = 起動直後の解決失敗
    /// (例: ペイン工場 <see cref="IPaneFactory{T}"/> の登録漏れ、貢献の ctor 引数変更)を単体テストで捕まえる。
    /// </summary>
    [Collection("AvaloniaStatics")] // TreeDataGrid の source = Avalonia の静的な弱イベント表を触る
    public class EditorCompositionTests
    {
        private sealed class NoopOperationsBridge : ZenEditor.Operations.Hosting.IMainThreadInvoker, ZenEditor.Operations.Editor.IEditorLifetime
        {
            public Task<T> InvokeAsync<T>(Func<Task<T>> func, CancellationToken cancellation) => func();
            public bool RequestShutdown() => false;
        }

        private static ServiceProvider Build()
        {
            var services = new ServiceCollection();
            ServiceConfig.RegisterModules(services);
            services.AddSingleton(new ZenProject());
            services.AddSingleton<IContentMount>(new ContentMount(new List<PathPair>()));
            services.AddSingleton<IClipboardService>(_ => new HeadlessClipboard());
            var bridge = new NoopOperationsBridge();
            services.AddSingleton<ZenEditor.Operations.Hosting.IMainThreadInvoker>(bridge);
            services.AddSingleton<ZenEditor.Operations.Editor.IEditorLifetime>(bridge);
            return services.BuildServiceProvider(new ServiceProviderOptions { ValidateOnBuild = true, ValidateScopes = true });
        }

        private sealed class HeadlessClipboard : IClipboardService
        {
            public Task SetTextAsync(string text) => Task.CompletedTask;
            public Task<string?> GetTextAsync() => Task.FromResult<string?>(null);
        }

        [Fact]
        public void FullEditorComposition_ValidatesOnBuild_AndResolvesPaneFactories()
        {
            using ServiceProvider provider = Build();

            // 複数ペイン化した VM は root から直接ではなく lease 工場経由で取る(閉じたら scope ごと破棄)。
            Assert.NotNull(provider.GetRequiredService<IPaneFactory<ContentBrowserViewModel>>());
            Assert.NotNull(provider.GetRequiredService<IPaneFactory<SceneOutlinerViewModel>>());
            Assert.NotNull(provider.GetRequiredService<IContentBrowserNavigator>());
            // MainWindowViewModel の依存(ペイン工場を含む)が登録済みであることは ValidateOnBuild が保証する。
        }
    }
}
