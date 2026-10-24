using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Input.Cook;

namespace ZenEditor.Input
{
    /// <summary>入力定義ドメインのモジュール。型レジストリへの自己登録(<see cref="InputContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class InputModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, InputContribution>();
        }
    }

    /// <summary>InputAction('INPA')/InputMappingContext('INMC')を中央レジストリへ自己登録する貢献。factory 付きなので "New Asset" に出る。</summary>
    public sealed class InputContribution : IModuleContribution
    {
        private readonly IAssetTypeRegistry _types;

        public InputContribution(IAssetTypeRegistry types) => _types = types;

        public void Contribute()
        {
            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(InputActionAsset),
                DisplayName = "Input Action",
                AccentColor = "#C0A03E",
                Factory = new InputActionFactory(),
                // product 無し(参照元コンテキストの cook が畳む)。ランタイムが単体で読むことは無い。
            });

            _types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(InputMappingContextAsset),
                DisplayName = "Input Mapping Context",
                AccentColor = "#D0B050",
                Factory = new InputMappingContextFactory(),
                Cooker = new InputMappingContextCooker(_types),
                // ランタイム(ResInputMappingContext)はソース(ZTFS)を読めない → cook 出力(ZPRB)を登録する。
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
