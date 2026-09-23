using Microsoft.Extensions.DependencyInjection;
using ZenEditor.Core.Assets;
using ZenEditor.Core.Modules;
using ZenEditor.Curve.Cook;

namespace ZenEditor.Curve
{
    /// <summary>カーブ資産ドメインのモジュール。型レジストリへの自己登録(<see cref="CurveContribution"/>)を行う。</summary>
    [Module(ModuleKind.Runtime)]
    public sealed class CurveModule : IModule
    {
        public void RegisterServices(IServiceCollection services)
        {
            services.AddSingleton<IModuleContribution, CurveContribution>();
        }
    }

    /// <summary>
    /// CurveFloat / CurveVector / CurveLinearColor の 3 型を中央レジストリへ自己登録する貢献。
    /// factory 付きなので "New Asset" に出る。cooker は 3 型で共有(product も共有 = CurveProduct)。
    /// </summary>
    public sealed class CurveContribution : IModuleContribution
    {
        /// <summary>コンテンツブラウザの型色(3 型で共通 = カーブ系の見分け)。</summary>
        public const string AccentColor = "#4FA3A5";

        private readonly IAssetTypeRegistry _types;

        public CurveContribution(IAssetTypeRegistry types) => _types = types;

        public void Contribute() => Register(_types);

        /// <summary>登録本体(テストが同じ記述子を使うため公開)。</summary>
        public static void Register(IAssetTypeRegistry types)
        {
            var cooker = new CurveCooker(types);
            // ランタイムはソース(ZTFS)を読めない → cook 出力(ZPRB CurveProduct)を登録する。
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CurveFloatAsset),
                DisplayName = "Curve Float",
                AccentColor = AccentColor,
                Factory = new CurveFloatFactory(),
                Cooker = cooker,
                RuntimeUsesCookedOutput = true,
            });
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CurveVectorAsset),
                DisplayName = "Curve Vector",
                AccentColor = AccentColor,
                Factory = new CurveVectorFactory(),
                Cooker = cooker,
                RuntimeUsesCookedOutput = true,
            });
            types.RegisterType(new AssetTypeDescriptor
            {
                Type = typeof(CurveLinearColorAsset),
                DisplayName = "Curve Linear Color",
                AccentColor = AccentColor,
                Factory = new CurveLinearColorFactory(),
                Cooker = cooker,
                RuntimeUsesCookedOutput = true,
            });
        }
    }
}
