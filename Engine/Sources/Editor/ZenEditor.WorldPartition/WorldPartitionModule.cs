using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.WorldPartition.Model;
using ZenEditor.WorldPartition.Scene;

namespace ZenEditor.WorldPartition
{
    /// <summary>
    /// World Partition エディタ(真上から見た地図 + セルグリッド + 矩形ドラッグでロード領域)を登録する。
    /// 入口は Window > World Partition。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class WorldPartitionModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            // レベルに載るセル設定(ブロブ)。SceneService が IEnumerable<IEntityDocumentExtension> で拾う。
            services.AddSingleton<WorldPartitionLevelExtension>();
            services.AddSingleton<IEntityDocumentExtension>(sp => sp.GetRequiredService<WorldPartitionLevelExtension>());
            services.AddSingleton<LoadedRegionStore>();
            services.AddSingleton<IEntityFootprintProvider, MeshFootprintProvider>();
            services.AddSingleton<IModuleContribution, WorldPartitionContribution>();
        }
    }
}
