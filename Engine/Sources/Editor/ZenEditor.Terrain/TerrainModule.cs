using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.Terrain
{
    /// <summary>
    /// Terrain ドメイン(型 'TRRN' = <c>TerrainAsset</c> + 外部 cooker + .r16 importer)を
    /// 基盤の <c>IAssetTypeRegistry</c> へ自己登録するモジュール(Texture と同格の独立ドメイン)。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class TerrainModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, TerrainContribution>();
            // ドロップ配置(コンテンツブラウザ → アウトライナー/ビューポート): TransformComponent + TerrainComponent。
            services.AddSingleton<Core.Services.ISceneAssetSpawner, TerrainSceneSpawner>();
        }
    }
}
