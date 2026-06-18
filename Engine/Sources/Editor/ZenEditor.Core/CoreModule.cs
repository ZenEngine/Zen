using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Core.Services;

namespace ZenEditor.Core
{
    /// <summary>ZenEditor.Core が提供するサービスを登録するモジュール。</summary>
    public sealed class CoreModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IAssetTypeRegistry, AssetTypeRegistry>();
            services.AddSingleton<IAssetDatabase>(_ => new AssetDatabase());
            // TODO: エンジン連携が入ったら EmptyOutlinerDataSource / 実データソースへ差し替える。
            services.AddSingleton<IOutlinerDataSource, DummyOutlinerDataSource>();
        }
    }
}
