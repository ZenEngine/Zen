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
            // アセット型・インポータの中央レジストリ(本体既定を登録。プラグインは後勝ちで上書き可)。
            services.AddSingleton<IAssetTypeRegistry>(_ =>
            {
                var registry = new AssetTypeRegistry();
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = new AssetTypeId("World"),
                    DisplayName = "World",
                    Creator = new WorldCreator(),
                });
                registry.RegisterType(new AssetTypeDescriptor
                {
                    Type = new AssetTypeId("Texture2D"),
                    DisplayName = "Texture",
                });
                registry.RegisterImporter(new TextureImporter());
                return registry;
            });
            services.AddSingleton<ISourceRootRegistry, SourceRootRegistry>();
            services.AddSingleton<IAssetImportService>(sp => new AssetImportService(
                sp.GetRequiredService<IAssetTypeRegistry>(),
                sp.GetRequiredService<ISourceRootRegistry>(),
                sp));
            services.AddSingleton<IAssetDatabase>(_ => new AssetDatabase());
            // TODO: エンジン連携が入ったら EmptyOutlinerDataSource / 実データソースへ差し替える。
            services.AddSingleton<IOutlinerDataSource, DummyOutlinerDataSource>();
            services.AddSingleton<IUndoService, UndoService>();
            services.AddSingleton<ILogService>(_ => new LogService());
            services.AddSingleton<ISelectionService, SelectionService>();
        }
    }
}
