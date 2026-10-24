using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Effect.Cook;

namespace ZenEditor.Effect
{
    /// <summary>エフェクト資産ドメインのモジュール。型レジストリへの自己登録(<see cref="EffectContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class EffectModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, EffectContribution>();
            // 開いている Effect ドキュメントの置き場(エディタのタブと Operations の effect.edit が共有する)。
            // 参照先 Effect は保存済みのソースを索引から引く(EffectSystem.md §1-1)。
            services.AddSingleton<Editing.IEffectDocumentRegistry>(sp =>
            {
                IAssetRegistry? registry = sp.GetService<IAssetRegistry>();
                IContentMount? mount = sp.GetService<IContentMount>();
                IAssetTypeRegistry? types = sp.GetService<IAssetTypeRegistry>();
                Compile.EffectReferenceResolver? references = registry != null && mount != null && types != null
                    ? Compile.EffectReferenceResolvers.FromRegistry(registry, mount, new AssetSerializer(types))
                    : null;
                return new Editing.EffectDocumentRegistry(references);
            });
        }
    }

    /// <summary>
    /// Zen.Effect を中央レジストリへ登録する。ランタイムはソース(ZTFS)を読めないので cook 出力(EffectProduct)を登録する。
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
                Cooker = new EffectCooker(types),
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
