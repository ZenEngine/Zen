using Microsoft.Extensions.DependencyInjection;

namespace ZenEditor.Core.Modules
{
    /// <summary>
    /// エンジン同梱のビルトインアセット型(Level/Texture/StaticMesh/SkinnedMesh/Skeleton/Anim/UiLayout)を
    /// レジストリへ**自己登録**するモジュール。追加ドメイン(Material 等)と同じく、Core 基盤は型を知らず、
    /// このモジュールを外せばビルトイン型が丸ごと消える(Stride の compiler 集約 / UE の型モジュールと同型)。
    /// 将来は個々の型を独立プロジェクト(ZenEditor.Texture 等)へ切り出せる形。
    /// </summary>
    public sealed class BuiltinAssetTypesModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, BuiltinAssetTypesContribution>();
        }
    }
}
