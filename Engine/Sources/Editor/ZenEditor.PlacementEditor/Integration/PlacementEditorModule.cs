using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.PlacementEditor.Integration
{
    /// <summary>
    /// 配置エディタ(UI)のモジュール。Biome / Placement Graph の型別アセットエディタを本体へ統合する
    /// (<see cref="PlacementEditorContribution"/>)。1 モジュール = 1 コントリビュート。
    /// </summary>
    [Module(ModuleKind.Editor)]
    public sealed class PlacementEditorModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, PlacementEditorContribution>();
            // World Partition 地図のヒートマップ/バジェット/領域焼き(地図側は IPlacementMapSource だけを知る)。
            services.AddSingleton<ZenEditor.WorldPartition.Scene.IPlacementMapSource, PlacementMapSource>();
        }
    }
}
