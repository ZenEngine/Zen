using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;

namespace ZenEditor.Effect
{
    /// <summary>エフェクト資産ドメインのモジュール。型レジストリへの自己登録(<see cref="EffectContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class EffectModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, EffectContribution>();
        }
    }

    /// <summary>
    /// Zen.Effect を中央レジストリへ登録する。cook(ZPRB product)とランタイムの読み手は E1(EffectSystem.md §9)で足す —
    /// それまでは cooker 無し(編集と effect.compile による検査だけ)。
    /// </summary>
    public sealed class EffectContribution : IModuleContribution
    {
        public const string AccentColor = "#E0803A";

        private readonly IAssetTypeRegistry _types;

        public EffectContribution(IAssetTypeRegistry types) => _types = types;

        public void Contribute() => Register(_types);

        public static void Register(IAssetTypeRegistry types)
        {
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(EffectAsset),
                DisplayName = "Effect",
                AccentColor = AccentColor,
                Factory = new EffectFactory(),
            });
        }
    }
}
