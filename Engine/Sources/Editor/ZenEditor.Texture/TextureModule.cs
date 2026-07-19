using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Modules;

namespace ZenEditor.Texture
{
    /// <summary>
    /// Texture ドメイン(型 'TEX2' = <c>Texture2DAsset</c> + 外部 cooker + TGA/PNG importer)を
    /// 基盤の <c>IAssetTypeRegistry</c> へ**自己登録**するモジュール(Material と同格の独立ドメイン)。
    /// 基盤(Core/Content)は Texture を知らない —— このプロジェクトを外せば Texture 型が丸ごと消える。
    /// 名前空間は <c>ZenEditor.Core.Assets</c> のまま(論理語彙)、アセンブリだけ分離(=モジュール境界)。
    /// </summary>
    [Module(ModuleKind.Runtime)]
    public sealed class TextureModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, TextureContribution>();
        }
    }
}
